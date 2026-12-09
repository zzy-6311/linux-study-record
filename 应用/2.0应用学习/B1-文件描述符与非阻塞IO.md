# B1 教案：文件描述符（`fd`）、系统调用边界与非阻塞 I/O（C++ 版）

> **学习目标**：搞懂 Linux“一切皆文件”底层的三层关系、学会用 `fcntl` 设置非阻塞 I/O、吃透 `errno`（`EAGAIN` / `EINTR`）与部分读写（Short Count）陷阱、学会用 `strace` 透视系统调用，并手写健壮的 `readn`/`writen`。
> **本课特点**：全程现代 C++（`g++ -std=c++17`），从零逐层拆解，每段代码 15～20 行。

---

## 第一讲：Linux“一切皆文件”的底层三层结构

在 Linux 里，不管你操作的是**普通磁盘文件、串口（`/dev/ttyS0`）、I2C 设备、管道（Pipe）还是网络 Socket**，打开之后内核都会给你返回一个非负整数，叫**文件描述符（File Descriptor，简称 `fd`）**。

`fd` 本质上是进程内部一张数组的下标，背后对应着内核的三层结构：

```text
你的进程 (用户态拿到的只是整数 fd)        内核空间
+-------------------------+          +-----------------------+          +--------------------+
| 进程文件描述符表         |          | 系统打开文件表         |          | inode / 设备驱动    |
| fd=0 -> 标准输入 (stdin) |          | (记录当前读写偏移量    |          | (指向真实磁盘文件、 |
| fd=1 -> 标准输出 (stdout)|          |  和 O_NONBLOCK 标志)  |          |  串口或网卡驱动)   |
| fd=2 -> 标准错误 (stderr)|          +-----------------------+          +--------------------+
| fd=3 -> ----------------+--------->| open file entry       |--------->| 真实资源实体        |
+-------------------------+          +-----------------------+          +--------------------+
```

记住两个常识：
1. `0`、`1`、`2` 在程序启动时默认已被占满，你第一次调用 `::open` 或 `::pipe` 拿到的通常是 `3`（所以 `fd == 0` 是合法句柄，**`< 0` 才代表打开失败或无效**）。
2. 在 C++ 里调用 Linux 原生系统调用（如 `::open`、`::read`、`::write`、`::close`）时，前面加 `::` 表示明确调用全局 POSIX 系统调用，避免和类的成员函数重名。

### 小实验 1：打开、写入、读取一个文件并观察 `fd` 编号
保存为 `fd_basic.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra fd_basic.cpp -o fd_basic && ./fd_basic
```

```cpp
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

int main() {
    // O_CREAT: 不存在就创建；O_RDWR: 读写；O_TRUNC: 清空旧内容；0644: 文件权限
    int fd = ::open("demo.txt", O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0) {
        std::cerr << "open 失败: " << std::strerror(errno) << "\n";
        return 1;
    }
    std::cout << "成功拿到 fd = " << fd << "\n";

    const char* msg = "Linux_FD_Test";
    ::write(fd, msg, std::strlen(msg));

    ::lseek(fd, 0, SEEK_SET); // 把系统文件表里的“读写偏移量”拨回文件开头！

    char buf[32]{};
    ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    std::cout << "读回 " << n << " 字节: " << buf << "\n";

    ::close(fd);
    return 0;
}
```
*(思考：如果删掉 `::lseek(fd, 0, SEEK_SET);`，后面的 `::read` 会读到几个字节？为什么？)*

---

## 第二讲：阻塞 vs 非阻塞（`O_NONBLOCK`）与 `errno`

默认情况下，从管道、串口、网络 Socket 调用 `::read(fd, buf, len)` 是**阻塞（Blocking）**的：如果对方还没发数据过来，你的线程就会直接卡死在 `::read` 这一行休眠，直到有数据到达才返回。

如果你不想卡死（比如后面用 `epoll` 监听多个设备时），就需要用 **`::fcntl`** 把 `fd` 设为**非阻塞（`O_NONBLOCK`）**：
- 没数据时，`::read` **不会卡住**，而是立刻返回 **`-1`**，并把全局错误码 `errno` 设为 **`EAGAIN`**（或 `EWOULDBLOCK`，在 Linux 上两者数值相同）。
- **核心认知**：非阻塞模式下遇到 `errno == EAGAIN` **不是程序出错**，它的意思只是“现在暂时没数据，待会儿再来读”。

### 小实验 2：用匿名管道体验非阻塞读的 `EAGAIN`
保存为 `nonblock_pipe.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra nonblock_pipe.cpp -o nonblock_pipe && ./nonblock_pipe
```

```cpp
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

void set_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);          // 1. 先取出原有标志位
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);     // 2. 加上 O_NONBLOCK 写回去
}

int main() {
    int fds[2]{-1, -1};
    ::pipe(fds); // fds[0] 用来读，fds[1] 用来写
    set_nonblocking(fds[0]);

    char buf[16]{};
    // 第 1 次读：管道里现在没数据！
    ssize_t n = ::read(fds[0], buf, sizeof(buf) - 1);
    if (n < 0 && errno == EAGAIN) {
        std::cout << "第 1 次读没阻塞！返回 -1，errno = EAGAIN (" << std::strerror(errno) << ")\n";
    }

    // 往写端写入数据后，再读一次
    ::write(fds[1], "HELLO", 5);
    n = ::read(fds[0], buf, sizeof(buf) - 1);
    std::cout << "第 2 次读到 " << n << " 字节: " << buf << "\n";

    ::close(fds[0]);
    ::close(fds[1]);
    return 0;
}
```

---

## 第三讲：为什么工业代码绝不能只调一次 `read`/`write`？

新手写串口或网络代码最常写的 Bug 就是：
```cpp
::read(fd, buf, 100); // 以为肯定能一次性读满 100 字节！
```
在真实 Linux 系统里，哪怕是阻塞模式，一次 `::read`/`::write` 也经常会遇到这 **3 种边界情况**：

1. **部分读写（Short Count）**：你要读 100 字节，但内核缓冲区里目前只到了 30 字节，`::read` 会**直接返回 `30`** 而不是等你凑齐 100 字节；`::write` 同样可能因为发送缓冲区快满了而只发出去一半。所以必须用 `while` 循环把指针往后移，直到凑齐目标长度。
2. **信号中断（`errno == EINTR`）**：你的线程正在阻塞 `::read` 或 `::write` 时，进程突然收到一个操作系统信号，内核会提前把系统调用打断，返回 `-1` 并将 `errno` 设为 `EINTR`。**这同样不是出错**，在循环里看到 `errno == EINTR` 必须 `continue` 重试！
3. **对端关闭（EOF，返回 `0`）**：当管道写端全部关闭、或者网络对端断开连接时，`::read` 会返回 **`0`**。这时必须立刻结束循环，否则会变成死循环空转！

---

## 第四讲：用 `strace` 透视每一次系统调用

以后在板子上遇到“程序怎么卡住了”、“文件怎么打不开”、“到底发没发出去”之类的问题，**不要靠猜**，直接用 **`strace`** 把程序调用内核的每一条记录打出来！

对刚才的 `nonblock_pipe` 执行：
```bash
strace -tt -T -e trace=pipe2,fcntl,read,write,close ./nonblock_pipe
```
参数含义：
- `-tt`：打印微秒级时间戳
- `-T`：在每行末尾打印这次系统调用花了多少秒（比如 `<0.000014>`）
- `-e trace=...`：只过滤我们关心的系统调用，画面更清爽

你会在终端里亲眼看到类似这样的一行：
```text
13:15:02.123456 read(3, 0x7fff..., 15) = -1 EAGAIN (Resource temporarily unavailable) <0.000012>
```
**这就是内核给你的最真实证据**：调用了 `read`，传入 `fd=3`，试图读 `15` 字节，内核返回 `-1` 和 `EAGAIN`，耗时 `12` 微秒。

---

## 第五讲：课后循序渐进小练习（手写 `writen` 与 `readn`）

新建 `b1_handwrite.cpp`，**关闭 AI 补全**，补全下面两个在 Linux 系统编程里最常用的工具函数，并用底部的 `main()` 编译跑通：

- **`writen(int fd, const void* buf, size_t n)`**：循环写入直到把 `n` 字节全部写完。
  - 若 `::write` 返回 `-1` 且 `errno == EINTR`，继续重试；
  - 若是其他错误，返回 `-1`；
  - 成功返回总写入字节数 `n`。
- **`readn(int fd, void* buf, size_t n)`**：循环读取直到读满 `n` 字节或遇到 EOF。
  - 若 `::read` 返回 `-1` 且 `errno == EINTR`，继续重试；
  - 若是其他错误，返回 `-1`；
  - 若 `::read` 返回 `0`（对端关闭 EOF），立刻跳出循环，返回**实际已经读到的字节数**。

```cpp
#include <cassert>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <unistd.h>

ssize_t writen(int fd, const void* buf, size_t n) {
    const auto* ptr = static_cast<const char*>(buf);
    size_t left = n;
    while (left > 0) {
        // 你来写：调用 ::write(fd, ptr, left)，正确处理 EINTR、错误和指针推进
    }
    return static_cast<ssize_t>(n);
}

ssize_t readn(int fd, void* buf, size_t n) {
    auto* ptr = static_cast<char*>(buf);
    size_t left = n;
    while (left > 0) {
        // 你来写：调用 ::read(fd, ptr, left)，正确处理 EINTR、EOF(返回0)、错误和指针推进
    }
    return static_cast<ssize_t>(n - left);
}

int main() {
    int fds[2]{-1, -1};
    assert(::pipe(fds) == 0);

    // 测试 1：分两次写入，用 readn 一次性读满 10 字节
    assert(writen(fds[1], "Hello", 5) == 5);
    assert(writen(fds[1], "World", 5) == 5);

    char out[16]{};
    assert(readn(fds[0], out, 10) == 10);
    assert(std::memcmp(out, "HelloWorld", 10) == 0);

    // 测试 2：只写 4 字节后关闭写端，验证 readn 遇到 EOF 返回实际读到的 4 字节而非死循环
    assert(writen(fds[1], "TEST", 4) == 4);
    ::close(fds[1]);

    char partial[16]{};
    assert(readn(fds[0], partial, 10) == 4);
    assert(std::memcmp(partial, "TEST", 4) == 0);

    // 测试 3：边界 n == 0
    assert(readn(fds[0], partial, 0) == 0);

    ::close(fds[0]);
    std::cout << "[PASS] B1 readn/writen 全部边界测试通过!\n";
    return 0;
}
```
编译与观察命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined b1_handwrite.cpp -o b1_handwrite
./b1_handwrite
strace -tt -T -e trace=read,write,close ./b1_handwrite
```
