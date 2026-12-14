# C1 教案：TCP 基础、状态机排错与粘包/拆包治理（C++ 版）

> **学习目标**：从零掌握 Linux TCP Socket 编程的完整 API 流程、看懂三次握手/四次挥手以及 `TIME_WAIT` 与 `CLOSE_WAIT` 暴露的代码缺陷、理解 TCP 字节流为什么必然发生粘包/拆包、学会用 `tcpdump` 抓包观测，并手写一个工业级“2 字节长度头”拆包状态机。
> **本课特点**：全程现代 C++（`g++ -std=c++17`），所有 Socket 系统调用和 `tcpdump` 命令先给“工具说明书”，再上实战代码。

---

## 第一讲：Linux Socket 工具说明书（写网络程序必备的 6 个函数）

在 Linux 里，一个网络连接（Socket）本质上也是一个**文件描述符 `fd`**，连接建立后就能直接用 `::send`/`::recv`（甚至 `::read`/`::write`）收发字节。

### 1. 服务端 5 步曲 vs 客户端 2 步曲
```text
【服务端 (Server)】                         【客户端 (Client)】
1. ::socket()      创建监听 fd              1. ::socket()      创建连接 fd
2. ::setsockopt()  开启 SO_REUSEADDR        2. ::connect()  ------> (三次握手)
3. ::bind()        绑定本机 IP 和端口               |
4. ::listen()      开始监听排队                     |
5. ::accept()  <--- 取出一个已连上的客户端 fd <------+
       |                                           |
   ::recv / ::send  <====== 双向字节流收发 ======> ::send / ::recv
       |                                           |
   ::close()                                   ::close()
```

### 2. 核心结构体与函数速查（头文件 `<sys/socket.h>`, `<netinet/in.h>`, `<arpa/inet.h>`）
```cpp
// ① 创建 TCP Socket：AF_INET=IPv4，SOCK_STREAM=TCP 字节流
int fd = ::socket(AF_INET, SOCK_STREAM, 0);

// ② 开启端口复用（服务端必写！防止程序重启时报 Address already in use）
int opt = 1;
::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

// ③ 填地址结构体（记住：端口号必须用 htons 转成网络大端序！）
sockaddr_in addr{};
addr.sin_family = AF_INET;
addr.sin_port = htons(8888);                      // 主机序 -> 网络大端序
addr.sin_addr.s_addr = INADDR_ANY;                // 服务端监听本机所有网卡 (0.0.0.0)
// 客户端指定服务端 IP 时这样写：::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

// ④ 服务端绑定并监听：
::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
::listen(fd, 16); // 16 是等待队列长度

// ⑤ 服务端阻塞等待并接受一个新客户端（返回的是代表这个客户端的新 fd！）
int client_fd = ::accept(fd, nullptr, nullptr);

// ⑥ 客户端发起连接：
::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));

// ⑦ 收发数据（返回值 >0 表示实际收发字节数，==0 表示对端断开，==-1 表示出错）
ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
::send(client_fd, data, len, 0);
```

---

## 第二讲：TCP 状态机排错 —— `TIME_WAIT` 与 `CLOSE_WAIT`（面试必考）

TCP 建立连接要“三次握手”，断开连接要“四次挥手”。写嵌入式网络程序时，最常用 **`ss -tnp`** 查看当前所有 TCP 连接状态，其中有两个状态一旦大面积出现，就是最直接的排错线索：

1. **`TIME_WAIT`（正常但常挡路）**：
   - **谁会出现**：**主动先调用 `::close()` 断开连接的那一方**，在四次挥手最后会停留约 60 秒（2MSL），确保最后的 ACK 送达并等旧包在网络里消散。
   - **常见踩坑**：你刚按 Ctrl+C 重启服务端，立刻再启动时 `::bind` 报错 `Address already in use`，就是因为端口还停在 `TIME_WAIT`。
   - **解法**：服务端 `::bind` 之前务必加上 **`::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, ...)`**！

2. **`CLOSE_WAIT`（99% 是你代码写出了 Bug！）**：
   - **谁会出现**：**被动关闭的一方**收到对方的断开通知（`::recv` 已经返回 `0`）后，自己代码却**忘了调用 `::close(client_fd)`**！
   - **后果**：连接永远卡在 `CLOSE_WAIT` 不释放，久而久之 `fd` 耗尽，程序报 `Too many open files` 崩溃。
   - **铁律**：只要 `::recv` 返回 `0`（对端断开），**必须立刻关闭对应的 `client_fd`**（或交给 A3 的 `FdGuard` 自动关闭）。

---

## 第三讲：为什么 TCP 必然会出现“粘包”和“拆包”？

很多人误以为：“我调一次 `send("HELLO", 5)`，对方调一次 `recv` 就一定刚好收到 `"HELLO"`。”
**大错特错！** TCP 底层是一根**没有消息边界的字节流（Stream）水管**：
- **粘包**：你连续调 3 次 `send("AA")`，操作系统为了省带宽（Nagle 算法或发送缓冲合并），可能把它们拼成 `"AAAAAA"` 一次性发出去，对方一次 `recv` 收到一大坨！
- **拆包（半包）**：你调 1 次 `send` 发 4000 字节，受限于网卡 MTU（通常 1500 字节），数据被拆成 3 个包发过去，对方第一次 `recv` 只拿到前 1460 字节！

### 工业级标准解法：显式长度头 + 接收缓冲状态机
既然 TCP 没有边界，我们就自己在应用层定边界——最经典、最通用的协议格式是 **“2 字节大端长度头 + 载荷”**：

```text
+------------------+-------------------------+
| 2 字节大端长度 L |      L 字节真实载荷      |
+------------------+-------------------------+
例如发 "HELLO"(5字节): [0x00, 0x05] ['H','E','L','L','O']
```

接收端维护一个动态字节缓存 `std::vector<uint8_t> rx_buf_`：
1. 每次 `::recv` 读到多少字节，就全部追加到 `rx_buf_` 末尾。
2. 用 `while` 循环不断检查 `rx_buf_`：
   - 如果 `rx_buf_.size() < 2`：连长度头都没收齐（拆包），退出循环等下次 `recv`。
   - 解析出 2 字节大端长度 `len`。
   - 如果 `rx_buf_.size() < 2 + len`：载荷还没收齐（拆包），退出循环等下次 `recv`。
   - 如果收齐了：切出 `len` 字节交给业务处理，把这 `2 + len` 字节从 `rx_buf_` 头部删掉，**继续 `while` 循环**（因为后面可能还粘着下一帧！）。

---

## 第四讲：小实验 —— 亲眼复现粘包，并用 `tcpdump` 抓包观察

### 1. 服务端 `tcp_server.cpp`（故意不做拆包）
```cpp
#include <arpa/inet.h>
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

    ::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    ::listen(listen_fd, 8);
    std::cout << "服务端监听 8888 端口，等待连接...\n";

    int client_fd = ::accept(listen_fd, nullptr, nullptr);
    char buf[256]{};
    while (true) {
        ssize_t n = ::recv(client_fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break; // 对端关闭(0)或出错(-1)
        buf[n] = '\0';
        std::cout << "[一次 recv 收到 " << n << " 字节]: " << buf << "\n";
    }
    ::close(client_fd);
    ::close(listen_fd);
    return 0;
}
```

### 2. 客户端 `tcp_client.cpp`（连续快速发 5 条消息）
```cpp
#include <arpa/inet.h>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8888);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "连接失败!\n";
        return 1;
    }

    const char* msg = "[MSG]";
    for (int i = 0; i < 5; ++i) {
        ::send(fd, msg, std::strlen(msg), 0); // 连续发 5 次
    }
    ::close(fd);
    return 0;
}
```

### 3. `tcpdump` 抓包工具说明书与运行步骤
编译两个程序：
```bash
g++ -std=c++17 -Wall -Wextra tcp_server.cpp -o tcp_server
g++ -std=c++17 -Wall -Wextra tcp_client.cpp -o tcp_client
```
开 **3 个 WSL 终端**同时观察：
- **终端 1（抓包）**：
  ```bash
  sudo tcpdump -i lo -nn -X port 8888
  ```
  *(参数说明：`-i lo` 抓本机回环网卡；`-nn` 不反解域名直接显示 IP 和端口；`-X` 同时按十六进制和 ASCII 打印载荷字节；`port 8888` 只过滤 8888 端口)*
- **终端 2（启服务端）**：`./tcp_server`
- **终端 3（跑客户端）**：`./tcp_client`

你会看到终端 2 很可能只打印了 **1 次或 2 次** `[一次 recv 收到 25 字节]: [MSG][MSG][MSG][MSG][MSG]`——5 条消息彻底粘在了一起！同时在终端 1 里可以清楚看到三次握手（`Flags [S]`、`[S.]`、`[.]`）、合并发送的载荷以及四次挥手（`Flags [F.]`）。

---

## 第五讲：课后核心手写过关（手写“2 字节长度头”拆包状态机）

新建 `c1_handwrite.cpp`，**关闭 AI 补全**，补全 `FrameParser` 类里的 `pack()`（封包）和 `feed()`（喂入任意碎片的字节流，切出所有完整帧并回调 `on_frame`），并用底部的测试 `main()` 跑通**粘包、逐字节拆包、超长非法帧防护**三大边界测试！

```cpp
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

class FrameParser {
public:
    static constexpr uint16_t kMaxPayload = 1024; // 防恶意超大长度头把内存撑爆

    // 1. 你来写封包函数：把 payload 打包成 [2字节大端长度 + payload字节] 返回
    static std::vector<uint8_t> pack(const std::string& payload) {
        std::vector<uint8_t> out;
        // 提示：uint16_t len = static_cast<uint16_t>(payload.size());
        // 先 push_back 高 8 位、低 8 位，再把 payload 字节追加进去
        return out;
    }

    // 2. 你来写流式拆包函数：
    //    ① 把收到的 [data, data + len) 追加到 buf_ 末尾
    //    ② while 循环检查 buf_：
    //       - 不足 2 字节 -> break 等下次数据
    //       - 解析 2 字节大端长度 body_len
    //       - 若 body_len > kMaxPayload -> 清空 buf_ 并返回 false（非法帧）
    //       - 若 buf_.size() < 2 + body_len -> break 等下次数据
    //       - 提取出完整字符串传给 on_frame(...)
    //       - 用 buf_.erase(buf_.begin(), buf_.begin() + 2 + body_len) 移出已处理字节
    bool feed(const uint8_t* data, size_t len,
              const std::function<void(const std::string&)>& on_frame) {
        // ...
        return true;
    }

private:
    std::vector<uint8_t> buf_;
};

int main() {
    FrameParser parser;
    std::vector<std::string> received;
    auto collect = [&](const std::string& msg) { received.push_back(msg); };

    // 测试 1：粘包（把 2 帧拼成一整块一次性喂进去）
    auto f1 = FrameParser::pack("Hello");
    auto f2 = FrameParser::pack("RK3588_Gateway");
    std::vector<uint8_t> glued = f1;
    glued.insert(glued.end(), f2.begin(), f2.end());

    assert(parser.feed(glued.data(), glued.size(), collect));
    assert(received.size() == 2);
    assert(received[0] == "Hello" && received[1] == "RK3588_Gateway");

    // 测试 2：极端拆包（每次只喂 1 个字节！）
    received.clear();
    auto f3 = FrameParser::pack("SplitByteByByte");
    for (uint8_t b : f3) {
        assert(parser.feed(&b, 1, collect));
    }
    assert(received.size() == 1 && received[0] == "SplitByteByByte");

    // 测试 3：非法超长帧防护（长度头 = 5000 > kMaxPayload）
    uint8_t bad_hdr[2] = {0x13, 0x88}; // 0x1388 == 5000
    assert(!parser.feed(bad_hdr, 2, collect));

    std::cout << "[PASS] C1 粘包/拆包状态机全部边界测试通过!\n";
    return 0;
}
```
编译验证命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined c1_handwrite.cpp -o c1_handwrite && ./c1_handwrite
```
