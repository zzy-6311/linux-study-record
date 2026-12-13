# B5 教案：`mmap` 内存映射、`eventfd` 与零拷贝理念（C++ 版）

> **学习目标**：搞懂传统 `read`/`write` 为什么慢、`mmap` 与 `DMA-BUF` 如何消除内存拷贝，掌握 `::mmap`/`::munmap`、`::eventfd`（跨线程用 `fd` 互相唤醒）和 `SIGINT`/`SIGTERM` 信号优雅退出的完整用法，并完成模块 B 的流水线收官验证。
> **本课特点**：全程现代 C++（`g++ -std=c++17 -pthread`），所有新系统调用先给“工具说明书”，再上短代码实验。

---

## 第一讲：为什么传统 `read`/`write` 慢？`mmap` 与 `DMA-BUF` 的零拷贝理念

当你用传统的 `::read(fd, user_buf, size)` 读取大文件或摄像头视频帧时，数据在内存里其实被折腾了 **2 次拷贝**：

```text
【传统 read/write 路径（2 次拷贝 + 系统调用上下文切换）】
磁盘/摄像头 --(DMA 拷贝)--> 内核空间缓冲区 (Page Cache) --(CPU 拷贝)--> 用户空间 user_buf
                                                            ↑
                                                 1080p120 帧率下 CPU 搬运极耗性能！

【mmap 零拷贝路径（省掉 CPU 拷贝！）】
磁盘/外设 --(DMA 拷贝)--> 内核物理内存页
                                ↑
                    (内核页表直接映射到用户态虚拟地址)
                                ↑
                      用户空间直接用指针读写！
```

- **`mmap` 的核心魔法**：内核并没有把数据复制到用户空间，而是修改了你进程的**虚拟内存页表**，让你拿到一个普通指针 `void* addr`，**直接指向内核里那块物理内存页**！读指针就是读文件，写指针就是改文件。
- **延伸到你简历上的 RK3588 `DMA-BUF`（`5.74 ms` P95 延迟）**：
  在多媒体/AI 视觉流水线里，摄像头（V4L2）、RGA 缩放、NPU 推理、DRM 显示都是不同的硬件引擎。`DMA-BUF` 本质上是用一个 **`fd`（句柄）** 在内核里代表同一块物理内存——各个模块之间只传递这个整数 `fd`（或者用 `mmap` 映射查看），**全程零 CPU 拷贝**，延迟才能从 `21.60 ms` 压到 `5.74 ms`。

---

## 第二讲：`::mmap` 工具说明书与 `SIGBUS` 崩溃实验

### 1. 工具说明书（头文件 `<sys/mman.h>` + `<unistd.h>`）
```cpp
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

// 1. 映射文件到内存：
//    addr   : 传 nullptr，让内核自动挑一段空闲虚拟地址
//    length : 要映射的字节数（如 4096）
//    prot   : 权限，PROT_READ（可读）| PROT_WRITE（可写）
//    flags  : MAP_SHARED（修改会同步写回文件，多进程共享可见）或 MAP_PRIVATE（私有副本，不改原文件）
//    fd     : open 打开的文件描述符
//    offset : 文件偏移量（必须是页大小 4096 的整数倍，通常传 0）
//    返回值 : 成功返回首地址指针；失败返回 MAP_FAILED（注意：不是 nullptr！）
void* ptr = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
if (ptr == MAP_FAILED) { /* 处理错误 */ }

// 2. 用完必须解除映射（注意：解除映射前可以先把 fd close 掉，映射依然有效！）
::munmap(ptr, 4096);
```

**经典大坑：`SIGBUS`（总线错误）**
如果刚创建的新文件大小是 **0 字节**，你没先调用 `::ftruncate(fd, 4096)` 把文件撑大，就直接 `mmap` 4096 字节并往里写数据，内核发现对应偏移量根本没有磁盘页支撑，会立刻发 **`SIGBUS`** 把进程当场打死！

### 小实验 1：用 `mmap` 修改文件、查 `/proc/<PID>/maps` 并故意触发 `SIGBUS`
保存为 `mmap_demo.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra -g mmap_demo.cpp -o mmap_demo && ./mmap_demo
```

```cpp
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sys/mman.h>
#include <unistd.h>

int main() {
    int fd = ::open("mmap_test.bin", O_CREAT | O_RDWR | O_TRUNC, 0644);
    ::ftruncate(fd, 4096); // 试着把这一行注释掉再运行，亲眼看 SIGBUS (Bus error) 崩溃！

    void* addr = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (addr == MAP_FAILED) {
        std::cerr << "mmap 失败: " << std::strerror(errno) << "\n";
        ::close(fd);
        return 1;
    }
    ::close(fd); // 映射建立后即可关闭 fd，不影响 addr 使用

    auto* p = static_cast<char*>(addr);
    std::strcpy(p, "Hello_MMAP_ZeroCopy!");
    std::cout << "写入成功，当前 PID=" << ::getpid() << "，内容=" << p << "\n";

    ::munmap(addr, 4096);
    return 0;
}
```
*(动手验证：运行完 `cat mmap_test.bin` 确认文件已经被修改；然后注释掉 `::ftruncate(fd, 4096);` 重新运行，观察 `Bus error` 崩溃！)*

---

## 第三讲：`eventfd` 工具说明书 —— 怎么把“线程通知”变成一个 `fd`？

B3/B4 里我们用 `std::condition_variable` 在线程间发通知。但到了下一章模块 C，主循环要靠 **`epoll_wait`** 同时监听网络 Socket、串口和定时器——**`epoll` 只认文件描述符 `fd`，不认 `condition_variable`！**

Linux 专门提供了一个超好用的系统调用 **`::eventfd`**（头文件 `<sys/eventfd.h>`）：它创建一个纯内存的虚拟文件描述符 `efd`，内部只有一个 64 位计数器：
- **唤醒方（任意子线程）**：往 `efd` 里 `::write` 一个 `uint64_t val = 1;`（计数器 +1，`efd` 立刻变成可读状态，如果主循环在 `epoll_wait`，会被瞬间唤醒！）。
- **等待方（主线程）**：从 `efd` 里 `::read` 一个 `uint64_t count`（读出累计被唤醒的次数，同时内核自动把计数器清零）。

### 小实验 2：子线程用 `eventfd` 唤醒阻塞中的主线程
保存为 `eventfd_demo.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra -pthread eventfd_demo.cpp -o eventfd_demo && ./eventfd_demo
```

```cpp
#include <chrono>
#include <cstdint>
#include <iostream>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

int main() {
    // 创建 eventfd：初始计数 0，flags=0（阻塞模式；配合 epoll 时传 EFD_NONBLOCK）
    int efd = ::eventfd(0, 0);

    std::thread worker([efd]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        uint64_t one = 1; // 必须严格是 8 字节 uint64_t！
        ::write(efd, &one, sizeof(one));
        std::cout << "[子线程] 已通过 eventfd 发送唤醒信号!\n";
    });

    std::cout << "[主线程] 正在阻塞等待 eventfd...\n";
    uint64_t count = 0;
    ::read(efd, &count, sizeof(count)); // 一直休眠，直到子线程 write 才瞬间醒来！
    std::cout << "[主线程] 被唤醒! 收到通知次数 = " << count << "\n";

    worker.join();
    ::close(efd);
    return 0;
}
```

---

## 第四讲：信号处理工具说明书 —— 优雅响应 `SIGINT` 与 `SIGTERM`

在 Linux 上停止一个后台服务通常有两种方式：
1. 你在终端按 **Ctrl+C** → 系统发送 **`SIGINT`** 信号。
2. `systemd` 执行 `systemctl stop` 或 `kill <PID>` → 系统发送 **`SIGTERM`** 信号。

如果不处理这两个信号，程序会被直接粗暴杀死，来不及保存数据或清理资源。标准轻量级处理方式（头文件 `<csignal>`）：
```cpp
#include <csignal>

// 信号处理函数里只能修改 volatile sig_atomic_t（绝对不能在里面用 std::cout、malloc、加锁！）
volatile std::sig_atomic_t g_quit = 0;

void handle_signal(int /*sig*/) {
    g_quit = 1;
}

int main() {
    std::signal(SIGINT, handle_signal);  // 接管 Ctrl+C
    std::signal(SIGTERM, handle_signal); // 接管 systemd 停止信号

    while (!g_quit) {
        // 主循环定期检查 g_quit
    }
    // 走到这里后安全通知各个子线程 stop()、join()、关闭 fd！
}
```
*(硬核铁律：信号处理函数 `handle_signal` 随时可能打断主线程任意一行代码，所以里面**绝对禁止调用 `std::cout`、`printf`、`new` 或加 `mutex` 锁**，只允许改一个全局标志位或往 `eventfd` 写 1 字节！)*

---

## 第五讲：模块 B 阶段收官验收

### 验收 1（面试白板题）：默画零拷贝对比图
合上本教案，在纸上或笔记里用自己的话画出：
1. 传统 `read`/`write` 数据从磁盘/摄像头到用户空间的 2 次拷贝路径。
2. `mmap` 与你 RK3588 项目里的 `DMA-BUF` 是怎么省掉 CPU 拷贝、从而把 P95 延迟从 `21.60 ms` 压到 `5.74 ms` 的。

### 验收 2（模块 B 综合流水线实战）
把 **B2（工作线程）+ B4（你手写的 `RingBuffer<int>`）+ B5（`SIGINT`/`SIGTERM` 优雅退出）** 串成一个完整的小程序 `b_pipeline.cpp`：
1. **采集线程**：每 `10ms` 往 `RingBuffer` 里塞一个递增整数，直到收到退出标志。
2. **消费线程**：循环 `rb.pop(val, 100)`，把取到的数据打印出来。
3. **主线程**：注册 `SIGINT` 和 `SIGTERM` 处理函数，循环等待 `!g_quit`；当你按下 **Ctrl+C** 时，主线程立刻停采集线程 → 调用 `rb.stop()` 唤醒消费线程 → `join()` 回收两个线程 → 打印 `优雅退出完成!`。
4. 分别用 **ASan+UBSan** 和 **TSan** 编译运行，按下 Ctrl+C 验证**零泄漏、零数据竞争、无卡死**退出！
