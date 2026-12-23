# D1 教案：Linux 串口（UART）原始模式收发（C++ 版）

> **本课唯一目标**：在 Linux 用户态（不写任何内核驱动）通过 `/dev/tty*` 操作串口，搞懂为什么必须关闭 TTY 默认的“键盘模式”切到**原始模式（Raw Mode）**，掌握 `termios` 配置波特率 / 8N1 / 读超时的完整语法，并在 WSL 上用 `socat` 虚拟串口跑通二进制字节流 100% 原样收发。

---

## 第一节：为什么不能直接 `::open` + `::read` 读串口？

在 Linux 里，串口就是一个普通的设备文件（比如 RK3588 板载串口 `/dev/ttyS3`、USB 转串口 `/dev/ttyUSB0`），理论上拿到 `fd` 就能用 B1 的 `::read` / `::write`。

**但有一个大坑**：Linux 的串口归 **TTY 终端子系统**管，默认开启的是**“规范模式（给人类敲键盘登录终端用的）”**！如果你直接读写二进制传感器帧，内核会自作聪明帮你做 4 件坏事：
1. **自动回显（Echo）**：你发给它的每个字节它又原路弹回来，两边互发直接死循环。
2. **篡改回车换行**：收到 `0x0D`（`\r`）会被悄悄改成 `0x0A`（`\n`）！
3. **吞掉流控与控制字符**：收到 `0x11`/`0x13`（软流控）会被直接吃掉；收到 `0x03`（Ctrl+C）甚至可能触发信号中断！
4. **按行缓冲**：不凑齐一个换行符 `0x0A`，`::read` 死活不返回。

**标准解法**：打开串口后，用 `<termios.h>` 把串口切成**原始模式（Raw Mode）**，告诉内核：“别帮我翻译任何字节，来什么原样交给我！”

---

## 第二节：新工具与 `termios` 语法说明书

### 1. WSL 没接硬件怎么办？用 `socat` 造一对虚拟串口！
在终端敲下面一行命令（需要提前 `sudo apt install -y socat`）：
```bash
socat -d -d pty,raw,echo=0 pty,raw,echo=0
```
屏幕会打印两行类似下面的设备路径：
```text
N PTY is /dev/pts/3
N PTY is /dev/pts/4
```
这两个虚拟串口就像被一根物理导线接在了一起：**往 `/dev/pts/3` 写什么，从 `/dev/pts/4` 就能原样读到什么**（挂着这个终端别关，另开终端跑你的 C++ 程序即可；以后在 RK3588 上只需把路径换成 `/dev/ttyS*` 或 `/dev/ttyUSB0`，C++ 代码一行都不用改！）。

### 2. 配置串口的 5 步标准语法（头文件 `<termios.h>` + `<fcntl.h>`）
```cpp
// ① 打开串口设备：
//    O_RDWR   : 可读可写
//    O_NOCTTY : 【必加】不要让这个串口变成当前进程的控制终端（防止收到 0x03 杀进程）
int fd = ::open("/dev/ttyS3", O_RDWR | O_NOCTTY);

// ② 读出串口当前配置到 termios 结构体
termios tty{};
::tcgetattr(fd, &tty);

// ③ 切成纯原始模式（神器函数 cfmakeraw：一行帮你清掉回显、行缓冲、回车转换、软流控！）
::cfmakeraw(&tty);

// ④ 设置波特率（如 B9600 / B115200）与 8N1（8数据位、无校验、1停止位）
::cfsetspeed(&tty, B115200);
tty.c_cflag |= (CLOCAL | CREAD); // 忽略调制解调器状态线，开启接收器
tty.c_cflag &= ~CSIZE;
tty.c_cflag |= CS8;              // 8 位数据位
tty.c_cflag &= ~PARENB;          // 无奇偶校验 (N)
tty.c_cflag &= ~CSTOPB;          // 1 位停止位 (1)

// ⑤ 设置读超时（单位是 0.1 秒！）：
//    VMIN=0, VTIME=10 表示：有数据立刻返回；如果完全没数据，最多等 1.0 秒后返回 0（绝不死等！）
tty.c_cc[VMIN]  = 0;
tty.c_cc[VTIME] = 10;

// ⑥ 清空旧缓冲并让新配置立刻生效（TCSANOW）
::tcflush(fd, TCIFLUSH);
::tcsetattr(fd, TCSANOW, &tty);
```

---

## 第三节：完整实验 —— 二进制“毒字节”原样收发验证

保存为 `uart_demo.cpp`，编译：`g++ -std=c++17 -Wall -Wextra uart_demo.cpp -o uart_demo`

```cpp
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <termios.h>
#include <unistd.h>

int open_uart_raw(const std::string& dev, speed_t baud) {
    int fd = ::open(dev.c_str(), O_RDWR | O_NOCTTY);
    if (fd < 0) {
        std::cerr << "打开串口 " << dev << " 失败: " << std::strerror(errno) << "\n";
        return -1;
    }

    termios tty{};
    ::tcgetattr(fd, &tty);
    ::cfmakeraw(&tty);               // 试着注释掉这一行，亲眼看毒字节被篡改！
    ::cfsetspeed(&tty, baud);

    tty.c_cflag |= (CLOCAL | CREAD);
    tty.c_cflag &= ~CSIZE;
    tty.c_cflag |= CS8;
    tty.c_cflag &= ~PARENB;
    tty.c_cflag &= ~CSTOPB;

    tty.c_cc[VMIN]  = 0;
    tty.c_cc[VTIME] = 10;            // 最多等 1 秒

    ::tcflush(fd, TCIFLUSH);
    if (::tcsetattr(fd, TCSANOW, &tty) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char* argv[]) {
    if (argc < 3) {
        std::cerr << "用法: ./uart_demo <发送端串口> <接收端串口>\n";
        std::cerr << "示例: ./uart_demo /dev/pts/3 /dev/pts/4\n";
        return 1;
    }

    int tx_fd = open_uart_raw(argv[1], B115200);
    int rx_fd = open_uart_raw(argv[2], B115200);
    if (tx_fd < 0 || rx_fd < 0) return 1;

    // 专门挑选最容易被 TTY 默认模式篡改/吞掉的 6 个“毒字节”：
    // 0x03(Ctrl+C), 0x0D(\r), 0x0A(\n), 0x11(XON软流控)
    uint8_t tx_buf[6] = {0xAA, 0x03, 0x0D, 0x0A, 0x11, 0x55};
    ::write(tx_fd, tx_buf, sizeof(tx_buf));

    // 循环读满 6 字节（记得 B1 学的部分读写，串口同样可能分两次到达！）
    uint8_t rx_buf[6]{};
    size_t got = 0;
    while (got < sizeof(rx_buf)) {
        ssize_t n = ::read(rx_fd, rx_buf + got, sizeof(rx_buf) - got);
        if (n <= 0) break; // 超时返回 0 或出错
        got += static_cast<size_t>(n);
    }

    std::printf("收到 %zu 字节: ", got);
    for (size_t i = 0; i < got; ++i) std::printf("%02X ", rx_buf[i]);
    std::printf("\n");

    assert(got == 6 && std::memcmp(tx_buf, rx_buf, 6) == 0);
    std::cout << "[PASS] D1 串口原始模式二进制收发 100% 一致!\n";

    ::close(tx_fd);
    ::close(rx_fd);
    return 0;
}
```

### 运行步骤（2 个 WSL 终端）
1. **终端 1**：运行 `socat -d -d pty,raw,echo=0 pty,raw,echo=0`，记下打印出的两个路径（比如 `/dev/pts/3` 和 `/dev/pts/4`）。
2. **终端 2**：运行 `./uart_demo /dev/pts/3 /dev/pts/4` → 立刻看到输出 `AA 03 0D 0A 11 55` 并 `[PASS]`！
   *(注：如果在 RK3588 上用杜邦线短接了某个硬件串口的 TX 和 RX，只需执行 `./uart_demo /dev/ttyS3 /dev/ttyS3` 即可自发自收测试！)*

---

## 第四节：10 分钟轻量小练习

1. **故意搞破坏验证**：在 `uart_demo.cpp` 里把 `::cfmakeraw(&tty);` 注释掉，顺便把 `socat` 的命令去掉 `raw`（即 `socat -d -d pty pty`）再跑一次，亲眼观察 `0x0D` 被篡改或程序卡住/断言失败的现象，然后恢复 `::cfmakeraw(&tty);`。
2. **进阶思考（串联 C5）**：以后在网关项目 E 里，如果你不想单独为串口开一个阻塞线程，只需在 `open` 时加上 `O_NONBLOCK`（非阻塞），就能直接把串口的 `rx_fd` 用 `epoll_ctl` 挂进 C5 的 `epoll` 主循环里，和 TCP 网络连接一起统一接收数据！
