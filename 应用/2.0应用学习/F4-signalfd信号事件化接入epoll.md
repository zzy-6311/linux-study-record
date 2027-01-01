# F4 教案：`signalfd` 信号事件化接入 `epoll`（C++ 版）

> **本课唯一目标**：把 `SIGINT`（Ctrl+C）和 `SIGTERM`（`systemctl stop`）也变成一个普通的 **`fd`** 塞进 **`epoll`**——至此凑齐 Linux 现代事件循环的“四大天王”（Socket + `eventfd` + `timerfd` + `signalfd`），实现**零轮询、零异步安全隐患的秒级优雅停机**。

---

## 第一节：为什么 `signalfd` 比传统的 `g_quit = 1` 更好用？

在 B5/D5 里，我们用 `volatile std::sig_atomic_t g_quit = 1;` 来接管退出信号。但在 `epoll` 主循环里，它有两个小别扭：
1. **叫不醒 `epoll_wait`**：如果 `epoll_wait(..., -1)` 正在死睡，按 Ctrl+C 虽会触发 `EINTR` 醒来，但如果信号恰好卡在判断 `while (!g_quit)` 和进入 `epoll_wait` 的缝隙里到达，程序就会错过退出标志继续死睡！
2. **回调限制极多**：传统信号处理函数里不能打日志、不能加锁、不能调 `new`。

**`signalfd` 的优雅做法**：先把信号“拦下来不让它打断程序”，转而让内核把它投递进一个 **`sfd` 文件**。你按 Ctrl+C 时，`sfd` 立刻变成**可读**，直接叫醒 `epoll_wait`——你在主循环里想打日志、关 Socket、通知子线程全都能安全正常干！

---

## 第二节：`signalfd` 从零语法说明书（3 步固定模板）

头文件：`#include <csignal>`（或 `<signal.h>`）+ `#include <sys/signalfd.h>`。

```cpp
// ① 制作一份“我要拦截哪些信号”的名单（sigset_t）
sigset_t mask;
::sigemptyset(&mask);               // 先清空名单
::sigaddset(&mask, SIGINT);         // 加入 Ctrl+C
::sigaddset(&mask, SIGTERM);        // 加入 systemctl stop / kill 默认信号

// ② 【必写！绝不能漏！】告诉内核屏蔽这些信号的默认处理动作，改由 signalfd 接收
//    （多线程程序里，这一步必须在创建任何子线程之前执行，让所有子线程自动继承！）
::sigprocmask(SIG_BLOCK, &mask, nullptr);

// ③ 创建非阻塞的 signalfd（第 1 个参数传 -1 表示新建）
int sfd = ::signalfd(-1, &mask, SFD_NONBLOCK);
```

当 `epoll_wait` 被 `sfd` 叫醒时，从 `sfd` 读出一个 **`signalfd_siginfo`** 结构体，里面直接告诉你收到的是几号信号（`ssi_signo`）：
```cpp
signalfd_siginfo info{};
ssize_t n = ::read(sfd, &info, sizeof(info));
if (n == sizeof(info)) {
    std::cout << "收到信号编号: " << info.ssi_signo << "\n"; // 2=SIGINT, 15=SIGTERM
}
```

---

## 第三节：完整实验 —— `epoll` 统一掌管 `timerfd` + `signalfd`

保存为 `signalfd_demo.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra signalfd_demo.cpp -o signalfd_demo && ./signalfd_demo
```

```cpp
#include <csignal>
#include <cstdint>
#include <iostream>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

void add_to_epoll(int epfd, int fd) {
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    ::epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

int main() {
    // 1. 屏蔽 SIGINT/SIGTERM 并创建 signalfd
    sigset_t mask;
    ::sigemptyset(&mask);
    ::sigaddset(&mask, SIGINT);
    ::sigaddset(&mask, SIGTERM);
    ::sigprocmask(SIG_BLOCK, &mask, nullptr); // 试着注释掉这一行看现象！
    int sfd = ::signalfd(-1, &mask, SFD_NONBLOCK);

    // 2. 再挂上 F3 学过的 1 秒定时器
    int tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    itimerspec spec{};
    spec.it_value.tv_sec = 1;
    spec.it_interval.tv_sec = 1;
    ::timerfd_settime(tfd, 0, &spec, nullptr);

    // 3. 把两个 fd 一起交给 epoll
    int epfd = ::epoll_create1(0);
    add_to_epoll(epfd, sfd);
    add_to_epoll(epfd, tfd);

    std::cout << "已启动 (PID=" << ::getpid() << ")！按 Ctrl+C 或另开终端 kill 试试优雅退出..." << std::endl;

    epoll_event ready[8];
    bool running = true;
    int ticks = 0;

    while (running) {
        int n = ::epoll_wait(epfd, ready, 8, -1);
        for (int i = 0; i < n; ++i) {
            int fd = ready[i].data.fd;
            if (fd == tfd) {
                uint64_t exp = 0;
                ::read(tfd, &exp, sizeof(exp));
                std::cout << "[timerfd] tick=" << ++ticks << std::endl;
            } else if (fd == sfd) {
                signalfd_siginfo info{};
                if (::read(sfd, &info, sizeof(info)) == sizeof(info)) {
                    // 在普通主循环里，可以放心用 cout / Logger / 关资源，没有任何信号限制！
                    std::cout << "[signalfd] 收到信号 " << info.ssi_signo
                              << (info.ssi_signo == SIGINT ? " (SIGINT)" : " (SIGTERM)")
                              << "，执行清理并优雅退出!" << std::endl;
                    running = false;
                }
            }
        }
    }

    ::close(epfd);
    ::close(tfd);
    ::close(sfd);
    return 0;
}
```

### 运行观察（两种停机方式全测）
1. 直接运行 `./signalfd_demo`，等几秒后按 **Ctrl+C** → 立刻打印 `收到信号 2 (SIGINT)，执行清理并优雅退出!`。
2. 重新运行 `./signalfd_demo`，另开终端敲 `kill $(pidof signalfd_demo)`（发送 `SIGTERM=15`）→ 立刻打印 `收到信号 15 (SIGTERM)，执行清理并优雅退出!`。

---

## 第四节：10 分钟轻量小练习

1. **故意漏掉 `sigprocmask` 验证**：把 `::sigprocmask(SIG_BLOCK, &mask, nullptr);` 注释掉重新跑，按 Ctrl+C——你会发现程序被默认动作**当场直接打死**，完全走不到你写的 `if (fd == sfd)` 分支！记住：`sigprocmask(SIG_BLOCK)` 和 `signalfd` 永远是成对绑定的。
2. **顺手记下“现代 Linux `epoll` 万物皆 `fd` 全家福”**（网关项目 E 主循环就用这 4 样）：
   - `listen_fd` / `client_fd` / `uds_fd` / `uart_fd`（收外部数据）
   - `eventfd`（接收其他线程的通知）
   - `timerfd`（周期心跳/采样闹钟）
   - `signalfd`（优雅响应 `SIGINT`/`SIGTERM` 停机）
