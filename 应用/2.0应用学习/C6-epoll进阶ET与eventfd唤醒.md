# C6 教案：`epoll` 进阶 —— 边缘触发（ET）与 `eventfd` 唤醒（C++ 版）

> **本课目标**：在你已经用熟 C5 默认 `epoll` 的基础上，往上迈两小步：① 搞懂**边缘触发（`EPOLLET`）**为什么必须配非阻塞循环读到 `EAGAIN`；② 把 B5 学过的 **`eventfd`** 挂进 `epoll`，让别的线程能瞬间叫醒休眠中的 `epoll_wait` 实现优雅退出。

---

## 第一节：默认模式（LT）vs 边缘触发（ET）差在哪？

C5 里我们只写了 `ev.events = EPOLLIN;`，这是 `epoll` 的默认模式，叫**水平触发（LT, Level-Triggered）**。如果改成 `ev.events = EPOLLIN | EPOLLET;`，就开启了**边缘触发（ET, Edge-Triggered）**。

用“喝水”一句话分清两者的区别：
- **LT（C5 默认，省心）**：只要内核接收缓冲区里**还剩 1 个字节没读完**，下一次 `epoll_wait` **依然会反复喊你**“里面还有数据，快来读！”。
- **ET（加了 `EPOLLET`，高效但严格）**：只有**新数据刚到达那一瞬间**才喊你 **1 次**！如果你这次只读了 4 字节（缓冲区里还剩 6 字节没读），下次 `epoll_wait` **再也不会喊你了**，剩下 6 字节会永远卡死在内核里！

### 用 ET 模式必须同时遵守两条铁律（把 B1 的知识用起来！）
1. **必须把 `client_fd` 设为非阻塞（`O_NONBLOCK`）**（否则读空后会卡死在最后一次 `::recv`）。
2. **醒来后必须用 `while (true)` 循环 `::recv`**，一直读到返回 `-1` 且 **`errno == EAGAIN`**，确保把缓冲区彻底榨干！

```cpp
// ET 模式标准“喝干缓冲区”模板：
while (true) {
    char buf[1024]{};
    ssize_t r = ::recv(fd, buf, sizeof(buf) - 1, 0);
    if (r > 0) {
        // 正常处理这 r 字节（如回显）
    } else if (r == 0) {
        // 对端挂断 -> 从 epoll 删除并 close(fd)
        break;
    } else {
        if (errno == EINTR) continue;                       // 被信号打断，重试
        if (errno == EAGAIN || errno == EWOULDBLOCK) break; // 彻底读空了！正常退出循环
        // 其他真错误 -> 删除并 close(fd)
        break;
    }
}
```

---

## 第二节：怎么从别的线程瞬间叫醒休眠的 `epoll_wait`？

思考一个实际问题：主线程正在 `epoll_wait(epfd, ..., -1)` 里安静休眠等网络包，此时**另一个工作线程**想通知主线程“赶紧优雅停机”或“MQTT 刚收到一条新控制指令”，怎么办？

答案就是把 **B5 学过的 `::eventfd`** 当作一个普通 `fd` 直接登记进 `epoll`！
```cpp
int stop_efd = ::eventfd(0, EFD_NONBLOCK); // 创建非阻塞 eventfd
add_to_epoll(epfd, stop_efd, EPOLLIN);     // 同样挂进 epoll_ctl！

// 任意其他线程想唤醒主循环时，只需往 stop_efd 写 8 字节整数 1：
uint64_t one = 1;
::write(stop_efd, &one, sizeof(one));
// -> 主线程的 epoll_wait 零延迟瞬间醒来，看到 ready_fd == stop_efd 就执行收尾退出！
```

---

## 第三节：动手实验 —— 体验 ET 读空 vs 卡死，以及按回车优雅停机

保存为 `epoll_et_demo.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra -pthread epoll_et_demo.cpp -o epoll_et_demo && ./epoll_et_demo
```

```cpp
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <iostream>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

void set_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

void add_to_epoll(int epfd, int fd, uint32_t events) {
    epoll_event ev{};
    ev.events = events;
    ev.data.fd = fd;
    ::epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8888);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) return 1;
    ::listen(listen_fd, 16);

    int epfd = ::epoll_create1(0);
    int stop_efd = ::eventfd(0, EFD_NONBLOCK);
    add_to_epoll(epfd, listen_fd, EPOLLIN);
    add_to_epoll(epfd, stop_efd, EPOLLIN);

    // 后台线程：在服务端终端按一下回车，就通过 eventfd 叫醒主循环优雅退出！
    std::thread stopper([stop_efd]() {
        std::cin.get();
        uint64_t one = 1;
        ::write(stop_efd, &one, sizeof(one));
    });

    std::cout << "[ET 服务端] 监听 8888 端口（在本窗口按回车可优雅停机）...\n";
    epoll_event ready[32];
    bool running = true;

    while (running) {
        int n = ::epoll_wait(epfd, ready, 32, -1);
        for (int i = 0; i < n; ++i) {
            int fd = ready[i].data.fd;
            if (fd == stop_efd) {
                uint64_t dummy = 0;
                ::read(stop_efd, &dummy, sizeof(dummy));
                std::cout << "[收到 eventfd 信号] 正在优雅关闭服务端!\n";
                running = false;
                break;
            } else if (fd == listen_fd) {
                int cfd = ::accept(listen_fd, nullptr, nullptr);
                if (cfd >= 0) {
                    set_nonblocking(cfd);
                    add_to_epoll(epfd, cfd, EPOLLIN | EPOLLET); // 开启 ET 模式！
                    std::cout << "[新连接 ET] fd=" << cfd << "\n";
                }
            } else {
                // 【故意搞破坏实验】：试着把下面 while (true) 去掉、只 recv 一次 4 字节，
                // 再在 nc 里发 "1234567890"，亲眼看 "567890" 卡死在内核里收不出来！
                while (true) {
                    char buf[5]{};
                    ssize_t r = ::recv(fd, buf, 4, 0); // 故意每次最多只读 4 字节，考验循环读空
                    if (r > 0) {
                        std::cout << "[ET 读到]: " << buf << "\n";
                        ::send(fd, buf, static_cast<size_t>(r), MSG_NOSIGNAL);
                    } else if (r == 0) {
                        ::epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
                        ::close(fd);
                        break;
                    } else {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        ::close(fd);
                        break;
                    }
                }
            }
        }
    }

    stopper.join();
    ::close(stop_efd);
    ::close(epfd);
    ::close(listen_fd);
    return 0;
}
```
**动手观察 2 件事**：
1. 正常跑起来，在终端 2 敲 `nc 127.0.0.1 8888` 发 `1234567890` → 即使每次只读 4 字节，`while` 循环也会立刻把 `1234`、`5678`、`90\n` 全部读空回显；接着在终端 1 按**回车**，亲眼看到服务端通过 `eventfd` 瞬间优雅退出。
2. 把代码里的 `while (true)` 删掉（只 `recv` 一次 4 字节）重跑，发 `1234567890` → 终端只回显了 `1234` 就彻底没动静了！另开终端敲 `ss -tnp | grep 8888`，你会看到 **`Recv-Q` 列里赫然积压着剩下的 7 个字节**！

---

## 第四节：动手小练习（自带自动化并发单测）

新建 `c6_handwrite.cpp`，补全下面的 `run_et_echo_server(int listen_fd, int stop_efd)`（要求：客户端用 `EPOLLIN | EPOLLET` + 非阻塞循环读空，每次最多读 4 字节来故意逼迫你的循环必须写对；收到 `stop_efd` 立刻干净退出），然后用底部的自动化测试 `main()` 一键跑通！

```cpp
#include <arpa/inet.h>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

void set_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

// 你来写：照着第三节的结构，把 listen_fd(EPOLLIN) 和 stop_efd(EPOLLIN) 放进 epoll；
// 客户端用 EPOLLIN | EPOLLET + 非阻塞 + while 循环每次最多 recv 4 字节直到 EAGAIN 原样回显；
// 收到 stop_efd 时清理 epfd 并返回！
void run_et_echo_server(int listen_fd, int stop_efd) {
    // ...
}

void run_test_client(uint16_t port, const std::string& msg) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    assert(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    assert(::send(fd, msg.data(), msg.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(msg.size()));

    std::string reply;
    char buf[64]{};
    while (reply.size() < msg.size()) {
        ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
        assert(r > 0);
        reply.append(buf, static_cast<size_t>(r));
    }
    assert(reply == msg);
    ::close(fd);
}

int main() {
    constexpr uint16_t kPort = 19006;
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kPort);
    addr.sin_addr.s_addr = INADDR_ANY;
    assert(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    assert(::listen(listen_fd, 16) == 0);

    int stop_efd = ::eventfd(0, EFD_NONBLOCK);
    std::thread srv(run_et_echo_server, listen_fd, stop_efd);

    std::thread c1(run_test_client, kPort, "Client1_Long_Message_ET");
    std::thread c2(run_test_client, kPort, "Client2_RK3588_Gateway!");
    c1.join();
    c2.join();

    uint64_t one = 1;
    assert(::write(stop_efd, &one, sizeof(one)) == sizeof(one));
    srv.join();

    ::close(stop_efd);
    ::close(listen_fd);
    std::cout << "[PASS] C6 epoll ET 读空 + eventfd 优雅退出全部测试通过!\n";
    return 0;
}
```
编译验证命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -pthread -fsanitize=address,undefined c6_handwrite.cpp -o c6_handwrite && ./c6_handwrite
```
