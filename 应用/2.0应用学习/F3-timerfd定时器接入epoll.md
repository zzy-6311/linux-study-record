# F3 教案：`timerfd` Linux 定时器接入 `epoll`（C++ 版）

> **本课唯一目标**：把“每隔 1 秒发一次心跳 / 采集一次数据”这种定时任务，也伪装成一个普通的 **`fd`** 挂进 **`epoll` 主循环**——彻底告别 `sleep_for` 阻塞线程，实现网络收发、串口读入与定时任务在同一个线程里互不干扰地跑。

---

## 第一节：为什么不能在 `epoll` 循环里写 `sleep_for`？

假设你的 `epoll` 主循环既要随时秒回客户端发来的控制指令，又要**每 1 秒发一次心跳**。
- 如果你在循环里写 `std::this_thread::sleep_for(1s)` → 这 1 秒内主循环彻底昏睡，客户端发指令根本没人理！
- **Linux 的优雅答案：`timerfd`**（和 B5/C6 的 `eventfd` 思路一模一样！）：
  内核给你一个“闹钟文件描述符 `tfd`”。每当闹钟到点，`tfd` 就自动变成**可读状态**，直接把休眠中的 `epoll_wait` 叫醒！

```text
                +--- tcp_fd     (网络来消息了 -> 立刻处理!)
epoll_wait -----+--- uart_fd    (串口来数据了 -> 立刻处理!)
                +--- timer_fd   (1秒闹钟响了 -> 发一次心跳/采样!)
```

---

## 第二节：`timerfd` 从零语法说明书（2 个函数 + 1 个结构体）

头文件：`#include <sys/timerfd.h>`。只需记住下面这 3 步：

### 1. 创建闹钟文件：`::timerfd_create`
```cpp
// CLOCK_MONOTONIC: 单调时钟（等价 B4 的 steady_clock，NTP 校时跳变也不会让定时器抽风！）
// TFD_NONBLOCK   : 配合 epoll 使用的非阻塞标志
int tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
```

### 2. 设定闹钟时间并启动：`itimerspec` + `::timerfd_settime`
```cpp
itimerspec spec{}; // 务必 {} 清零！
// it_value: 第一次响铃要等多久（若两个成员都为 0，代表停止定时器！）
spec.it_value.tv_sec  = 1; // 1 秒后首次触发
spec.it_value.tv_nsec = 0; // 纳秒部分（比如 500ms = tv_sec:0, tv_nsec:500'000'000）

// it_interval: 之后每隔多久循环响一次（若都为 0，代表只响 1 次的单次闹钟）
spec.it_interval.tv_sec  = 1;
spec.it_interval.tv_nsec = 0;

// 第 2 个参数填 0 表示相对时间（从现在开始倒计时）
::timerfd_settime(tfd, 0, &spec, nullptr);
```

### 3. 【必踩坑铁律】闹钟响了必须 `::read` 走 8 字节计数！
当 `epoll_wait` 被 `tfd` 唤醒后，**必须**从中读出一个 `uint64_t`（表示刚才这段时间里一共超时响了几次，通常为 `1`）：
```cpp
uint64_t expirations = 0;
::read(tfd, &expirations, sizeof(expirations));
```
**如果你忘了调 `::read`**，在默认的 `epoll` LT 模式下，`tfd` 会一直保持“可读”状态，导致 `epoll_wait` **瞬间疯狂空转吃满 100% CPU！**

---

## 第三节：完整实验 —— `epoll` 同时管定时器 + 终端键盘输入

保存为 `timerfd_demo.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra timerfd_demo.cpp -o timerfd_demo && ./timerfd_demo
```

```cpp
#include <cstdint>
#include <iostream>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <unistd.h>

// 小工具：设置定时器周期（单位：毫秒）；传 0 表示暂停
void set_timer_ms(int tfd, int interval_ms) {
    itimerspec spec{};
    if (interval_ms > 0) {
        spec.it_value.tv_sec     = interval_ms / 1000;
        spec.it_value.tv_nsec    = (interval_ms % 1000) * 1000000L;
        spec.it_interval.tv_sec  = spec.it_value.tv_sec;
        spec.it_interval.tv_nsec = spec.it_value.tv_nsec;
    }
    ::timerfd_settime(tfd, 0, &spec, nullptr);
}

int main() {
    // 1. 创建 1000ms 循环定时器
    int tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    set_timer_ms(tfd, 1000);

    // 2. 创建 epoll，同时盯住【定时器 tfd】和【标准输入 STDIN_FILENO(0)】!
    int epfd = ::epoll_create1(0);
    epoll_event ev{};
    ev.events = EPOLLIN;

    ev.data.fd = tfd;
    ::epoll_ctl(epfd, EPOLL_CTL_ADD, tfd, &ev);

    ev.data.fd = STDIN_FILENO; // 键盘标准输入也是 fd=0，同样能挂进 epoll！
    ::epoll_ctl(epfd, EPOLL_CTL_ADD, STDIN_FILENO, &ev);

    std::cout << "已启动! 每秒自动打点；输入 'f' 加速(300ms)、's' 减速(1000ms)、'q' 退出\n";

    int ticks = 0;
    epoll_event ready[8];
    bool running = true;
    while (running) {
        int n = ::epoll_wait(epfd, ready, 8, -1);
        for (int i = 0; i < n; ++i) {
            int fd = ready[i].data.fd;
            if (fd == tfd) {
                uint64_t exp = 0;
                ::read(tfd, &exp, sizeof(exp)); // 【必写】清掉本次响铃标志
                std::cout << "[定时器响] tick=" << ++ticks
                          << " (累计超时次数=" << exp << ")" << std::endl;
            } else if (fd == STDIN_FILENO) {
                char buf[32]{};
                ssize_t r = ::read(STDIN_FILENO, buf, sizeof(buf) - 1);
                if (r > 0) {
                    if (buf[0] == 'q') running = false;
                    else if (buf[0] == 'f') { set_timer_ms(tfd, 300);  std::cout << "-> 已切到 300ms!\n"; }
                    else if (buf[0] == 's') { set_timer_ms(tfd, 1000); std::cout << "-> 已切到 1000ms!\n"; }
                }
            }
        }
    }

    ::close(epfd);
    ::close(tfd);
    return 0;
}
```

### 运行观察
直接运行 `./timerfd_demo`：屏幕每秒稳稳打印一次 `tick`；你随时敲 `f` 回车，**不用重启线程、不用等上一秒睡完，立刻动态加速成 0.3 秒一次**！敲 `q` 回车秒退。

---

## 第四节：10 分钟轻量小练习

1. **故意体验忘记 `::read(tfd, ...)` 的后果**：把 `::read(tfd, &exp, sizeof(exp));` 注释掉重新跑一遍——你会亲眼看到屏幕疯狂滚屏刷爆 `tick`（CPU 直接拉满 100%！按 Ctrl+C 停掉并恢复该行）。
2. **思考如何放进网关项目 E**：把上面的 `STDIN_FILENO` 换成你 C5/C6 的 `listen_fd` 和 `client_fd`、`tfd` 就是心跳/上报定时器——哪怕你只用 1 个线程，也能同时丝滑处理多客户端网络指令和精准定时任务！
