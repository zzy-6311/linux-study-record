# C2 教案：第一个 TCP 服务端（C++ 版）

> **本课唯一目标**：搞懂服务端为什么会有 **`listen_fd`（迎宾）** 和 **`client_fd`（聊天）** 两个不同的 `fd`，学会服务端专属的 **4 个函数（`setsockopt` / `bind` / `listen` / `accept`）**，用 28 行 C++ 代码开门营业，让 `nc`（或你 C1 写的客户端）连进来通话。

---

## 第一节：这一课干什么？（为什么服务端有两个 `fd`？）

C1 里我们用 `nc -l 8888` 临时顶替了服务端，现在我们自己用 C++ 把它写出来。
写服务端只需要想通一个最核心的设计——**“门口迎宾员”和“包间服务员”分开**：

```text
1. ::socket()      --> 招一名门口迎宾员，拿到 listen_fd
2. ::setsockopt()  --> 允许端口立刻重用（防重启报错）
3. ::bind()        --> 给迎宾员挂上 "本机 8888 端口" 的工牌
4. ::listen()      --> 正式开门迎客！
5. ::accept()      --> 迎宾员领进 1 位客人，内核专门派一个【全新的 client_fd】负责陪他聊天！
       |
   对 client_fd 调用 ::recv() / ::send() 收发数据（和 C1 完全一样！）
       |
   聊完 ::close(client_fd) 和 ::close(listen_fd)
```

**死记一条铁律**：`listen_fd` **只负责 `accept` 领人进门，绝对不能对 `listen_fd` 调用 `send` / `recv`！** 真正收发数据永远是对 `accept` 返回的那个 **`client_fd`** 操作。

---

## 第二节：新语法说明书（服务端专属 4 个函数）

头文件和 C1 一样（`<sys/socket.h>`、`<netinet/in.h>`、`<arpa/inet.h>`、`<unistd.h>`），`send`/`recv` 也和 C1 完全相同，本课只新增这 4 个调用：

```cpp
// ① 开启端口复用（写在 bind 之前，固定模板）：
//    作用：防止你刚按 Ctrl+C 关掉服务端、立刻重新启动时 bind 报错 "Address already in use"
int opt = 1;
::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

// ② 填写服务端地址并绑定门牌号 ::bind：
sockaddr_in addr{};
addr.sin_family      = AF_INET;     // IPv4
addr.sin_port        = htons(8888); // 绑定 8888 端口（转网络大端序）
addr.sin_addr.s_addr = INADDR_ANY;  // INADDR_ANY(=0) 表示：本机所有网卡连进来的请求我都接！

// 返回：0 成功；-1 失败（例如端口已被别的程序占住）
int ret = ::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));

// ③ 开始开门监听 ::listen：
//    参数 8 表示：门口最多允许 8 个已连上的客户端排队等 accept 领进门
//    返回：0 成功；-1 失败
::listen(listen_fd, 8);

// ④ 阻塞等待并领进 1 位客户端 ::accept：
//    如果还没人连过来，程序就安静停在这一行休眠；
//    一旦有人连入，立刻返回一个【全新的 client_fd】专门跟这个客户端收发数据！
//    （后两个参数填 nullptr 表示暂时不关心对方的 IP 和端口）
int client_fd = ::accept(listen_fd, nullptr, nullptr);
```

---

## 第三节：28 行最小跑通实验

把下面代码保存为 `server.cpp`，编译：`g++ -std=c++17 -Wall -Wextra server.cpp -o server`

```cpp
#include <cerrno>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8888);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "bind 失败: " << std::strerror(errno) << "\n";
        ::close(listen_fd);
        return 1;
    }
    ::listen(listen_fd, 8);
    std::cout << "[服务端] 正在监听 8888 端口，等待客户端连入...\n";

    int client_fd = ::accept(listen_fd, nullptr, nullptr);
    std::cout << "[服务端] 客户端已连入! listen_fd=" << listen_fd
              << ", client_fd=" << client_fd << "\n";

    char buf[128]{};
    ssize_t n = ::recv(client_fd, buf, sizeof(buf) - 1, 0);
    if (n > 0) {
        std::cout << "[服务端] 收到消息: " << buf << "\n";
        const char* reply = "Server received OK!\n";
        ::send(client_fd, reply, std::strlen(reply), 0);
    }

    ::close(client_fd);
    ::close(listen_fd);
    return 0;
}
```

### 动手运行步骤（开 2 个 WSL 终端）
1. **终端 1 启动你的服务端**：`./server`（它会停在 `accept` 等待）。
2. **终端 2 用你 C1 写好的 `./client` 连它**（或者敲 `nc 127.0.0.1 8888` 随便打一行字回车）：
   - 看终端 1 打印出 `listen_fd=3, client_fd=4`——亲眼确认两个不同的 `fd`！
   - 你自己写的 C++ 客户端和 C++ 服务端正式完成了第一次跨进程通话！

---

## 第四节：10 分钟轻量小练习

把 `server.cpp` 里的“收一句就退出”升级成**“持续回显（Echo）服务端”**：
1. 拿到 `client_fd` 后，套一个 `while (true)` 循环调用 `::recv`：
   - 当 `n > 0` 时：打印收到的内容，并用 `::send(client_fd, buf, static_cast<size_t>(n), 0)` 原样发回给客户端；
   - 当 `n == 0` 时：说明客户端主动断开了，打印 `"客户端已挂断"` 并 `break` 跳出循环去 `::close(client_fd)`。
2. *(加分小尝试)*：想看看连上来的客户端 IP 和随机端口号？把 `accept(listen_fd, nullptr, nullptr)` 换成下面 5 行试试：
   ```cpp
   sockaddr_in peer{};
   socklen_t len = sizeof(peer);
   int client_fd = ::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer), &len);
   char ip[INET_ADDRSTRLEN]{};
   ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip)); // 需要 #include <arpa/inet.h>
   std::cout << "客人来自 " << ip << ":" << ntohs(peer.sin_port) << "\n";
   ```
