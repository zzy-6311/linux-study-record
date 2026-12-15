# C1 教案：第一个 TCP 客户端（C++ 版）

> **本课唯一目标**：先不管服务端怎么写（直接用 Linux 自带的一条命令当服务端），我们只认识 **IP + 端口号**，学会 **4 个函数（`socket` / `connect` / `send` / `recv`）**，用 22 行 C++ 代码主动连上对方并收发一句话。

---

## 第一节：这一课干什么？（IP、端口与拨号连接）

网络上两个程序通信，就像寄快递必须写**“哪栋楼 + 几号房间”**：
- **IP 地址（找哪台机器）**：每台机器的地址。其中 **`127.0.0.1`** 是每台 Linux 自带的“本机回环地址”——往 `127.0.0.1` 发数据就是发给自己这台电脑，不插网线也能练网络编程。
- **端口号 Port（找机器上的哪个程序）**：范围 `0 ~ 65535` 的整数。`0 ~ 1023` 被系统占了，我们自己写程序随便挑 `1024 ~ 65535` 之间的空闲数字（比如 `8888`）。

通信时，总得有一方先守在 `8888` 端口等电话（**服务端**），另一方主动拨号打过去（**客户端**）。本课我们只写**主动拨号的客户端**，流程只有一条直线：

```text
1. ::socket()   --> 买一部手机（拿到一个 fd）
2. ::connect()  --> 按目标的 IP + 端口拨号（连上服务端）
3. ::send()     --> 说话（发字节）
4. ::recv()     --> 听对方回话（收字节）
5. ::close()    --> 挂断（关闭 fd）
```

---

## 第二节：新语法说明书（1 个结构体 + 4 个函数）

需要 4 个系统头文件：`<sys/socket.h>`、`<netinet/in.h>`、`<arpa/inet.h>`、`<unistd.h>`。

### 1. 目标地址结构体：`sockaddr_in`
用来装“我要连谁的 IP 和端口”：
```cpp
sockaddr_in addr{};                              // 必须加 {} 清零！
addr.sin_family = AF_INET;                       // 固定填 AF_INET，代表 IPv4 地址
addr.sin_port   = htons(8888);                   // 端口号：用 htons() 转成网络规定的大端字节序
::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr); // 把字符串 IP 转成二进制填进 sin_addr
```

### 2. 客户端 4 个函数
```cpp
// ① 创建 TCP 套接字：AF_INET=IPv4, SOCK_STREAM=TCP, 0=默认协议
//    返回：>=0 为成功拿到的 fd；-1 为失败
int fd = ::socket(AF_INET, SOCK_STREAM, 0);

// ② 主动发起连接（历史原因需把 &addr 强转为通用地址指针 sockaddr*）
//    返回：0 为连接成功；-1 为失败（如对方没开机/没监听，errno 会是 Connection refused）
int ret = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));

// ③ 发送数据：往 fd 发 data_ptr 指向的 len 个字节，最后一项 flags 平时填 0
//    返回：>0 为实际发出的字节数；-1 为出错
ssize_t s = ::send(fd, data_ptr, len, 0);

// ④ 接收数据（如果对方还没发话，程序会安静停在这一行等）：
//    返回：>0 为收到的字节数；==0 表示对方主动挂断了连接；-1 为出错
char buf[128]{};
ssize_t r = ::recv(fd, buf, sizeof(buf) - 1, 0);
```

---

## 第三节：22 行最小跑通实验

把下面代码保存为 `client.cpp`，编译：`g++ -std=c++17 -Wall -Wextra client.cpp -o client`

```cpp
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(8888);
    ::inet_pton(AF_INET, "127.0.0.1", &server_addr.sin_addr);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) < 0) {
        std::cerr << "连接失败: " << std::strerror(errno) << "\n";
        ::close(fd);
        return 1;
    }
    std::cout << "连接成功！已发出问候，等待对方回复...\n";

    const char* msg = "Hello from my first C++ client!\n";
    ::send(fd, msg, std::strlen(msg), 0);

    char buf[128]{};
    ssize_t n = ::recv(fd, buf, sizeof(buf) - 1, 0);
    if (n > 0) std::cout << "收到对方回复 (" << n << " 字节): " << buf << "\n";

    ::close(fd);
    return 0;
}
```

### 动手运行步骤（开 2 个 WSL 终端）
1. **先故意试一次失败**：直接运行 `./client`。你会看到 `连接失败: Connection refused`（因为 8888 端口还没人守着）。
2. **终端 1 用一行命令启动临时服务端**：
   ```bash
   nc -l 8888
   ```
   *(`nc -l 8888` 会临时充当一个守在 8888 端口的服务端)*
3. **终端 2 运行你的客户端**：`./client`
   - 你会立刻在**终端 1** 看到客户端发来的 `Hello from my first C++ client!`；
   - 此时你的客户端正停在 `::recv` 等你回话——在**终端 1** 随便敲一句 `Hi, I got it!` 按回车，**终端 2** 就会立刻打印出收到的回复并干净退出！

---

## 第四节：10 分钟轻量小练习

把上面的 `client.cpp` 稍微改一下，变成**“连续对话版”**：
1. 连上 `nc -l 8888` 后，写一个 `while (true)` 循环：
   - 用 `std::string line; std::getline(std::cin, line);` 从你自己的键盘读一行字；
   - 如果输入的是 `"quit"` 就 `break` 退出循环去 `::close(fd)`；
   - 否则加上换行符 `\n` 用 `::send` 发给对面，再用 `::recv` 等对面回一句（如果 `recv` 返回 `0`，打印“对方已挂断”并 `break`）。
2. 编译后配合 `nc -l 8888` 来回聊几句，再试试在 `nc` 那边按 **Ctrl+C** 挂断，亲眼验证你的客户端 `::recv` 返回 `0` 并安全退出！
