# C5 教案：`epoll` 基础入门 —— 单线程同时接待多个客户端（C++ 版）

> **本课唯一目标**：解决 C2 服务端“一次只能陪 1 个客户端聊天”的死穴，从零学会 Linux **`epoll`** 的 **1 个结构体 + 3 个核心函数**，用最直白的默认模式写出单线程多客户端服务端，并升级成一个能开多个终端互发的简易群聊室。
> **本课约定**：只用最省心的默认模式，把 `epoll` 的基本骨架彻底用熟（进阶边缘模式留到 C6 再学）。

---

## 第一节：这一课解决什么问题？

回想一下你在 C2 写的回显服务端：如果同时开 **2 个终端** 敲 `nc 127.0.0.1 8888`：
- 服务端 `accept` 领进了客户端 1（`fd=4`），然后一头扎进 `while` 循环里阻塞在 `::recv(4, ...)`；
- 只要客户端 1 不说话，服务端就永远卡在 `recv(4)` 这一行，**根本腾不出手去 `accept` 客户端 2**，客户端 2 发什么都没人理！

**解决办法正是你之前直觉想到的那个“总管”——`epoll`**：
我们不再让主线程死守着某一个 `fd`，而是向 Linux 内核申请一个 **`epoll` 事件总管（`epfd`）**，把迎宾员 `listen_fd` 和所有连进来的 `client_fd` 全部登记到它名下：

```text
                      +---- listen_fd (fd=3，有新客人敲门时“可读”)
主线程 -> epoll_wait -+---- client_fd (fd=4，客人A发消息或挂断时“可读”)
          (安静休眠)   +---- client_fd (fd=5，客人B发消息或挂断时“可读”)
                      +---- client_fd (fd=6，客人C发消息或挂断时“可读”)

只要上面任意一个 fd 有动静，内核立刻叫醒 epoll_wait，并准确告诉你：“现在 fd=5 有数据来了！”
```

---

## 第二节：`epoll` 从零语法说明书（1 个结构体 + 3 个函数）

头文件：`#include <sys/epoll.h>`。只需记住下面这 4 样东西：

### 1. 事件登记卡：`epoll_event` 结构体
用来告诉内核“我要盯着哪个 `fd`，关心它的什么事”；醒来时内核也用它把结果报给你：
```cpp
epoll_event ev{};        // 务必加 {} 清零
ev.events  = EPOLLIN;    // 关心“可读事件”（对 listen_fd 是有新连接；对 client_fd 是收到数据或对方挂断）
ev.data.fd = target_fd;  // 顺手把 fd 编号记在卡片上，醒来靠它一眼认出是谁有动静！
```

### 2. 三个系统调用
```cpp
// ① 创建 epoll 总管实例（参数固定填 0）：
//    返回值 epfd 本身也是一个文件描述符，程序结束时记得 ::close(epfd)
int epfd = ::epoll_create1(0);

// ② 增/删监控名单 ::epoll_ctl：
//    添加监控：把 target_fd 登记进 epfd（返回 0 成功，-1 失败）
::epoll_ctl(epfd, EPOLL_CTL_ADD, target_fd, &ev);

//    移除监控：当某个客户端断开、准备 close(fd) 前，把它从总管名单里注销
::epoll_ctl(epfd, EPOLL_CTL_DEL, target_fd, nullptr);

// ③ 休眠等待事件发生 ::epoll_wait（核心主循环！）：
epoll_event ready_list[64]; // 准备一个空数组，让内核把本次“真正有动静的 fd”填进来
// 参数 3 (64)：数组最多装多少个事件
// 参数 4 (-1)：超时时间（毫秒）；-1 表示一直安静休眠直到有事件，>0 表示最多等多少毫秒
// 返回值 n   ：本次真正就绪的事件个数（一定 <= 64）；< 0 表示出错
int n = ::epoll_wait(epfd, ready_list, 64, -1);

// 只需要遍历前 n 个就绪事件（注意是 i < n，不是 i < 64！）
for (int i = 0; i < n; ++i) {
    int fd = ready_list[i].data.fd; // 直接拿出有动静的那个 fd！
}
```

---

## 第三节：清爽完整实验 —— 单线程同时陪多个客户端聊天

保存为 `epoll_server.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra epoll_server.cpp -o epoll_server && ./epoll_server
```

```cpp
#include <csignal>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

// 小封装：把一个 fd 按指定事件注册进 epoll
void add_to_epoll(int epfd, int fd) {
    epoll_event ev{};
    ev.events = EPOLLIN; // 默认模式：只要有数据可读或有新连接，就通知我
    ev.data.fd = fd;
    ::epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

int main() {
    std::signal(SIGPIPE, SIG_IGN); // C3 学过的保命习惯

    // 1. 和 C2 完全一样：创建并启动 listen_fd
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8888);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) return 1;
    ::listen(listen_fd, 16);

    // 2. 创建 epoll 总管，先把迎宾员 listen_fd 登记进去！
    int epfd = ::epoll_create1(0);
    add_to_epoll(epfd, listen_fd);
    std::cout << "[epoll 服务端] 已启动在 8888 端口，欢迎多个客户端同时连入...\n";

    epoll_event ready_list[64];
    while (true) {
        // 3. 安静休眠，等内核通知哪个 fd 有动静
        int n = ::epoll_wait(epfd, ready_list, 64, -1);
        for (int i = 0; i < n; ++i) {
            int fd = ready_list[i].data.fd;

            if (fd == listen_fd) {
                // 情况 A：迎宾员响了 -> 说明有新客人连入，accept 拿新 client_fd 并登记进 epoll！
                int client_fd = ::accept(listen_fd, nullptr, nullptr);
                if (client_fd >= 0) {
                    add_to_epoll(epfd, client_fd);
                    std::cout << "[新客户端连入] 分配 fd = " << client_fd << "\n";
                }
            } else {
                // 情况 B：某个包间响了 -> 说明该 client_fd 发来消息（或挂断了）
                char buf[256]{};
                ssize_t r = ::recv(fd, buf, sizeof(buf) - 1, 0);
                if (r > 0) {
                    std::cout << "[收到 fd=" << fd << "]: " << buf;
                    ::send(fd, buf, static_cast<size_t>(r), MSG_NOSIGNAL); // 原样回显
                } else {
                    // r == 0（对方挂断）或 r < 0（出错）：注销并关闭 fd！
                    std::cout << "[客户端断开] fd = " << fd << "\n";
                    ::epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
                    ::close(fd);
                }
            }
        }
    }
}
```

### 动手体验（开 3 个 WSL 终端）
1. **终端 1**：`./epoll_server`
2. **终端 2**：`nc 127.0.0.1 8888` → 你会在终端 1 看到 `[新客户端连入] 分配 fd = 5`（注：`3` 是 `listen_fd`，`4` 是 `epfd`！）
3. **终端 3**：再开一个 `nc 127.0.0.1 8888` → 终端 1 打印 `分配 fd = 6`！
4. 现在在终端 2 和终端 3 **随便交替打字回车**，两边都能瞬间收到回显；再按 Ctrl+C 关掉终端 2，终端 3 依然丝毫不受影响地继续正常聊天！

---

## 第四节：动手小练习 —— 15 分钟把回显服务端改成“多人群聊室”！

复制一份 `epoll_server.cpp` 改名为 `chat_room.cpp`，只加大约 12 行代码，就能把它变成一个真正的**局域网聊天室**：
1. 在 `main()` 里加一个容器记录当前所有在线客户端的 `fd`：
   ```cpp
   #include <unordered_set>
   std::unordered_set<int> clients;
   ```
2. **新客户端连入时**：除了 `add_to_epoll(epfd, client_fd)`，再写一句 `clients.insert(client_fd);`。
3. **收到某个 `fd` 发来的消息（`r > 0`）时**：不再只回显给自己，而是遍历 `clients`，把消息前面拼上 `"[fd=" + std::to_string(fd) + "] "` 后，用 `::send(..., MSG_NOSIGNAL)` **广播发给除 `fd` 自己以外的所有在线客户端**！
4. **某个 `fd` 断开时**：记得多写一句 `clients.erase(fd);`，把它从在线名单里删掉！

编译跑起来，开 **3 个 `nc 127.0.0.1 8888` 终端**，在任意一个窗口打字回车，亲眼看另外两个窗口瞬间同时收到群聊消息！
