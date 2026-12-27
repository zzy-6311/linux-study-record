# D4 教案：本机多进程通信 —— Unix Domain Socket（C++ 版）

> **本课唯一目标**：在已经学熟 C1/C2 TCP Socket 的基础上，**只多学 1 个结构体（`sockaddr_un`）和 1 个函数（`::unlink`）**，让同一台机器上的两个独立 C++ 进程通过本地 `.sock` 文件高效通信（无需占用端口号、不走网卡协议栈）。

---

## 第一节：这一课干什么？（用学熟的 Socket 做本机进程通信）

还记得 D2 里提到的场景吗？一个 GPIO 或串口只能被**唯一一个进程**独占，但如果板子上同时跑着“主网关进程”、“系统监控进程”和“调试终端进程”，它们之间怎么互相传数据？

**Unix Domain Socket（简称 UDS，本地套接字）** 是 Linux 应用工程里最顺手的本机通信方式——**它的代码和 C1/C2 的 TCP Socket 几乎 99% 一模一样**，只需要把地址从“IP + 端口号”换成“**一个本地文件路径（如 `/tmp/demo.sock`）**”：

```text
进程 A (monitor)                                   进程 B (gateway)
  ::connect("/tmp/demo.sock")  == 内核内存直传 ==>   ::accept("/tmp/demo.sock")
                               (不经过网卡/IP/端口!)
```

- **不用挑端口号**，不会和别的网络服务撞端口；
- **不走 TCP/IP 协议栈**，数据直接在内核内存里搬运，延迟更低；
- **无缝复用你学过的一切**：`::send(..., MSG_NOSIGNAL)`、`::recv == 0` 判断开、C4 长度头拆包、甚至直接塞进 **C5/C6 的 `epoll`**！

---

## 第二节：新语法说明书（只新增 1 个结构体 + 1 个函数 + 1 个宏）

头文件只需新增一个：`#include <sys/un.h>`（其余 `<sys/socket.h>`、`<unistd.h>` 全和 C1/C2 一样）。

### 1. 地址宏：`AF_UNIX`
创建 Socket 时，把第 1 个参数从 `AF_INET`（IPv4 网络）换成 **`AF_UNIX`**（本机文件通信）：
```cpp
int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
```

### 2. 地址结构体：`sockaddr_un`（替代 `sockaddr_in`）
```cpp
const char* sock_path = "/tmp/demo.sock";

sockaddr_un addr{};                  // 必须加 {} 清零，确保末尾有 '\0'！
addr.sun_family = AF_UNIX;           // 地址族：固定填 AF_UNIX
// 把路径字符串安全拷进 addr.sun_path（减 1 是为了给末尾 '\0' 留位置，防越界）
std::strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
```
*(注意：`addr.sun_path` 通常最多只能装约 107 个字符，所以工程里一般把 `.sock` 文件放在 `/tmp/` 或 `/run/` 下，路径短且干净。)*

### 3. 【必踩坑保命函数】`::unlink(sock_path)`
TCP 端口在进程退出后会释放（或短暂 `TIME-WAIT`）；但 UDS 会在磁盘上生成一个**实打实的 `.sock` 文件**。
**如果程序上次是 `kill -9` 崩溃退出的，那个 `.sock` 文件会永远留在 `/tmp/demo.sock` 上！** 下次重启调用 `::bind()` 会直接报错 **`Address already in use`**！

所以**服务端 `::bind()` 之前，必须固定先调一次 `::unlink()` 删掉残留旧文件**：
```cpp
::unlink(sock_path); // 如果文件存在就删掉；不存在也没关系（忽略返回值即可）
::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
```
*(程序正常退出收尾时，也顺手再 `::unlink(sock_path)` 一次清理现场。)*

---

## 第三节：30 行最小跑通实验 —— 接收本地上报的网关服务

保存为 `uds_server.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra uds_server.cpp -o uds_server && ./uds_server
```

```cpp
#include <cerrno>
#include <csignal>
#include <cstring>
#include <iostream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    const char* sock_path = "/tmp/demo.sock";

    int listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd < 0) return 1;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);

    ::unlink(sock_path); // 【关键】bind 前清掉上次残留的 .sock 文件！
    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "bind 失败: " << std::strerror(errno) << "\n";
        ::close(listen_fd);
        return 1;
    }

    ::listen(listen_fd, 8);
    std::cout << "[UDS 服务端] 正在监听 " << sock_path << " ...\n";

    int client_fd = ::accept(listen_fd, nullptr, nullptr);
    char buf[128]{};
    while (true) {
        ssize_t n = ::recv(client_fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) {
            std::cout << "[UDS 服务端] 发送端已断开\n";
            break;
        }
        buf[n] = '\0';
        std::cout << "[收到本机进程消息]: " << buf;
        ::send(client_fd, "ACK\n", 4, MSG_NOSIGNAL);
    }

    ::close(client_fd);
    ::close(listen_fd);
    ::unlink(sock_path); // 正常退出清理 .sock 文件
    return 0;
}
```

### 动手运行步骤（开 2 个 WSL 终端）
1. **终端 1**：启动 `./uds_server`（可顺手在终端 2 敲 `ls -l /tmp/demo.sock`，你会看到文件类型字母是 **`s`**，代表 Socket 文件！）。
2. **终端 2**：用 D1 装过的 `socat` 临时充当客户端连上去：
   ```bash
   socat - UNIX-CONNECT:/tmp/demo.sock
   ```
   随便打字回车（比如 `cpu_temp=48.2`），亲眼看到终端 1 立刻收到并回传 `ACK`！按 Ctrl+C 断开后，终端 1 干净退出，`/tmp/demo.sock` 也自动消失。

---

## 第四节：10 分钟轻量小练习

1. **亲自写一个 20 行的 `uds_client.cpp` 替代 `socat`**：
   - 步骤完全照搬 C1 客户端：把 `AF_INET` / `sockaddr_in` 换成 `AF_UNIX` / `sockaddr_un`（填 `/tmp/demo.sock`），调用 `::connect` 连上 `./uds_server`，每秒发一条 `"cpu_temp=48.2\n"` 并打印服务端回的 `ACK`。
   - *(选做加分，RK3588 上可直接读真温度)*：打开 `/sys/class/thermal/thermal_zone0/temp` 读出一个整数（单位是毫摄氏度，除以 `1000.0` 就是真实 CPU 温度！）发给 `./uds_server`。
2. **故意验证残留 `.sock` 坑**：运行 `./uds_server` 后，另开终端用 `kill -9 $(pidof uds_server)` 强杀它；敲 `ls /tmp/demo.sock` 会发现文件还留着！如果你把代码里的 `::unlink(sock_path);` 注释掉再重启，就会立刻复现 `bind 失败: Address already in use`。
