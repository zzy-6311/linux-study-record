# C3 教案：连接断开、状态观察与 `SIGPIPE` 防崩（C++ 版）

> **本课唯一目标**：看懂对方挂断连接时内核里发生了什么、学会用 **`ss -tnp`** 一眼查出网络连接状态（`ESTAB` / `TIME-WAIT` / `CLOSE-WAIT`），并用 **`MSG_NOSIGNAL`** 防住 Linux 网络编程里最阴险的 **`SIGPIPE` 静默崩溃**。

---

## 第一节：这一课干什么？（挂断连接的两个必踩坑）

C1 和 C2 里我们学会了连上和收发，但真实网络里**对方随时会断开连接**。如果不处理好断开，程序会出现两个极其常见的线上故障：

1. **漏关 `fd` 导致 `CLOSE-WAIT` 堆积**：
   对方挂断后，你的 `::recv()` 会返回 **`0`**。如果你忘了调用 `::close(fd)`，这条已经死掉的连接就会一直卡在 **`CLOSE-WAIT`** 状态不释放，久而久之 `fd` 耗尽，程序报 `Too many open files` 彻底瘫痪。
2. **往已经断掉的连接强行 `::send()`，导致整个进程被内核直接杀掉（`SIGPIPE`）**：
   Linux 有一个很反直觉的默认规矩——如果对方已经彻底断开了，你的程序还继续调用 `::send()` 往里硬写数据，内核会直接给你发一个 **`SIGPIPE` 信号**，**默认动作是立刻静默杀死你的整个程序**（甚至连一句异常报错都不会打印！）。

---

## 第二节：新语法与工具说明书（1 条命令 + 1 个参数）

### 1. Linux 网络连接查看神器：`ss -tnp`
在终端敲下面这条命令，就能实时看到本机所有 TCP 连接的状态（配合 `| grep 8888` 只看 8888 端口）：
```bash
ss -tnp | grep 8888
```
- `-t`：只看 TCP 连接
- `-n`：直接显示数字 IP 和端口（不花时间反查域名）
- `-p`：顺便显示这条连接属于哪个程序进程（Process）

**记住屏幕 `State` 列最常见的 4 个状态（面试必考）**：
| 状态名 | 大白话含义 | 需要担心吗？ |
|---|---|---|
| `LISTEN` | 服务端正在开门监听（`listen_fd`） | 正常 |
| `ESTAB` | 双方已连上，正在正常通话 | 正常 |
| `TIME-WAIT` | **主动先关掉连接**的一方，正常等待约 60 秒才彻底释放端口 | 正常（这就是 C2 要加 `SO_REUSEADDR` 的原因） |
| `CLOSE-WAIT` | 对方已经挂断了，但**你自己代码忘了调 `::close(fd)`**！ | **危险！99% 是自己代码漏关 `fd` 的 Bug！** |

### 2. 防 `SIGPIPE` 杀进程的两种写法（记住第一种最顺手）
```cpp
// 写法 A（最推荐，只需改 ::send 的第 4 个参数！）：
// 把原来的 0 改成 MSG_NOSIGNAL：如果对方断了，绝不发 SIGPIPE 杀进程，而是老老实实返回 -1 且 errno = EPIPE
ssize_t s = ::send(fd, data, len, MSG_NOSIGNAL);

// 写法 B（进程级兜底，写在 main() 开头，头文件 <csignal>）：
// 告诉内核：整个程序运行期间都忽略 SIGPIPE 信号，不要因此杀掉我
std::signal(SIGPIPE, SIG_IGN);
```

---

## 第三节：25 行最小实验 —— 亲眼抓获 `CLOSE-WAIT` 与 `SIGPIPE` 静默崩溃

保存为 `c3_demo.cpp`，编译：`g++ -std=c++17 -Wall -Wextra c3_demo.cpp -o c3_demo`

```cpp
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

int main() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8888);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "请先在另一个终端运行 nc -l 8888\n";
        return 1;
    }
    std::cout << "1. 已连上！现在去终端 3 查 ss，然后杀掉 nc，再回来按回车...\n";
    std::cin.get(); // 故意停在这里不 close(fd)，等你去观察 CLOSE-WAIT！

    // 2. 对方已经挂断后，故意强行连续 send 两次（第 1 次触发对方回 RST，第 2 次触发 SIGPIPE）
    // 【实验对比】：先用 0 跑一遍看程序静默崩掉；再把两个 0 都改成 MSG_NOSIGNAL 跑第二遍！
    ssize_t r1 = ::send(fd, "A", 1, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ssize_t r2 = ::send(fd, "B", 1, 0);

    std::cout << "3. 程序活下来了! r1=" << r1 << ", r2=" << r2
              << ", errno=" << std::strerror(errno) << "\n";
    ::close(fd);
    return 0;
}
```

### 动手观察 4 步曲（开 3 个 WSL 终端）
1. **终端 1** 启动临时服务端：`nc -l 8888`
2. **终端 2** 运行程序：`./c3_demo`（它会停在按回车处）
3. **终端 3** 查连接状态：`ss -tnp | grep 8888` → 你会看到 **`ESTAB`**。
4. 切回**终端 1** 按 **Ctrl+C** 强行杀掉 `nc`：
   - 立刻在**终端 3** 再敲一次 `ss -tnp | grep 8888` → 你会亲眼看到 `c3_demo` 这一端卡在了 **`CLOSE-WAIT`**！
   - 切回**终端 2** 按一下 **回车** → 你会发现第 3 句 `程序活下来了!` **根本没打印出来**，程序直接静默消失！紧接着敲 `echo $?`，终端会打印 **`141`**（`128 + 13`，13 号信号就是 `SIGPIPE`！）。
   - 现在把代码里 `::send` 的 `0` 改成 **`MSG_NOSIGNAL`**，重新编译再跑一遍，你会看到程序稳稳打印出：`程序活下来了! r1=1, r2=-1, errno=Broken pipe`！

---

## 第四节：10 分钟轻量小练习

1. 把 C2 练习里写的回显服务端加上两道保险：
   - 在 `main()` 开头加上 `std::signal(SIGPIPE, SIG_IGN);`（记得 `#include <csignal>`）；
   - 把里面的 `::send(...)` 最后一个参数也统一改成 `MSG_NOSIGNAL`，并检查如果 `::send` 返回 `-1`，就立刻打印错误并 `break` 退出循环关闭 `client_fd`。
2. 记住这条以后写所有 Linux 网络代码都要遵守的习惯：**`::recv` 返回 `0` 立刻 `::close` 防 `CLOSE-WAIT`；`::send` 一律带 `MSG_NOSIGNAL` 防 `SIGPIPE`。**
