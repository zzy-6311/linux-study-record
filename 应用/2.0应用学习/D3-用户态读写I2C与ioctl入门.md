# D3 教案：用户态读写 I2C 与 `::ioctl` 入门（C++ 版）

> **本课唯一目标**：在 Linux 用户态（不写内核驱动）通过 `/dev/i2c-*` 直接和 I2C 芯片对话，从零吃透 **`::ioctl`** 这个“设备控制万能函数”，学会先用 `i2cdetect` / `i2cget` 探测总线，再用现代 C++ 读取芯片寄存器，并亲眼用 `strace` 抓出填错从机地址时的 `ENXIO` 报错。

---

## 第一节：这一课干什么？（为什么除了 `read`/`write` 还需要 `ioctl`？）

在 Linux 里，打开 `/dev/i2c-1` 拿到的 `fd`，**代表的是一整条 I2C 总线控制器，而不是某一颗具体芯片**。同一条总线上可能同时挂着好几颗芯片（靠各自的 **7 位从机地址**区分，比如 `0x50`、`0x68`）。

这时候问题来了：调用 `::read(fd, ...)` 和 `::write(fd, ...)` 时，参数里只有 `fd`、缓冲区和长度——**你根本没法告诉内核“这次我要找哪个从机地址？”**

所以 Linux 专门提供了一个万能系统调用 **`::ioctl`（I/O Control）**，用来给设备驱动下达“读写数据以外的控制命令”：
```text
1. ::open("/dev/i2c-1", O_RDWR)      --> 打开 1 号 I2C 总线，拿到 fd
2. ::ioctl(fd, I2C_SLAVE, 0x50)      --> 下达控制命令：把本次通信的目标地址设为 0x50
3. ::write(fd, &reg_addr, 1)         --> 发送“我想读哪个寄存器编号”（例如 0x00）
4. ::read(fd, buf, len)              --> 读回该寄存器里的数据！
```

> **【硬件安全铁律】**：在 `i2cdetect` 扫描结果里，显示 **`UU`** 的地址表示**已经被内核驱动接管**（常是电源管理 PMIC、音频芯片等关键外设），**绝不要强行操作它们**！只读写自己外接的传感器/EEPROM，或确认安全的空闲设备。

---

## 第二节：新工具与语法说明书

### 1. 先别写代码！2 条命令行摸清 RK3588 上的 I2C 总线
安装探测工具：
```bash
sudo apt update && sudo apt install -y i2c-tools
```
探测总线与挂载的芯片：
```bash
i2cdetect -l          # 1. 列出板子上所有 I2C 总线编号（如 i2c-0, i2c-1, i2c-3...）
i2cdetect -y 3        # 2. 扫描 3 号总线上的所有从机地址（示例：3 换成你外接的总线号）
```
输出含义：
- `--`：该地址上没有设备回应。
- **`UU`**：该地址已被**内核驱动占用**（`ioctl(I2C_SLAVE)` 会报 `EBUSY`，请勿强行操作）。
- **`50` / `68` 等数字**：该地址（如 `0x50`）有芯片在线且**未被驱动占用**，可以直接在用户态读写！

也可以先用命令行试读一下 `0x50` 芯片的 `0x00` 寄存器：
```bash
sudo i2cget -y 3 0x50 0x00
```

### 2. `::ioctl` 与 I2C 常用语法说明书
需要头文件：`<sys/ioctl.h>`、`<linux/i2c-dev.h>`、`<fcntl.h>`、`<unistd.h>`。

```cpp
// ① 打开 I2C 总线设备节点（和普通文件完全一样）
int fd = ::open("/dev/i2c-3", O_RDWR);

// ② ::ioctl 通用函数签名：
//    int ioctl(int fd, unsigned long request, ...);
//    参数 1：打开的设备 fd
//    参数 2：控制命令码（每个驱动自己定义，I2C 里最常用的是 I2C_SLAVE）
//    参数 3：这条命令配套的参数（对 I2C_SLAVE 而言，直接传 7 位从机地址整数，如 0x50）
//    返回值：0 表示成功；-1 表示失败（原因看 errno，如已被驱动占用会报 EBUSY）
int ret = ::ioctl(fd, I2C_SLAVE, 0x50);

// ③ 读芯片寄存器的典型两步（先写 1 字节寄存器地址，再读回数据）：
uint8_t reg = 0x00;
ssize_t w = ::write(fd, &reg, 1);  // 若地址上根本没芯片应答，这里就会返回 -1 且 errno == ENXIO！
uint8_t val = 0;
ssize_t r = ::read(fd, &val, 1);   // 读回该寄存器里的 1 个字节
```

> **一个超重要的底层冷知识**：`::ioctl(fd, I2C_SLAVE, 0x50)` **此时并不会真的往 I2C 线上发任何电平信号**！它只是把 `0x50` 记在内核的文件记录里。真正往总线上发地址并检查芯片有没有应答（ACK），要等到后面调用 `::write()` / `::read()` 时才会发生——所以填了一个不存在的地址时，**`ioctl` 会返回 `0`（假装成功），真正的 `ENXIO` 报错是在 `write`/`read` 时才蹦出来的！**

---

## 第三节：完整实验 —— 读取 I2C 寄存器并用 `strace` 抓 `ENXIO`

保存为 `i2c_demo.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra i2c_demo.cpp -o i2c_demo
# 用法：sudo ./i2c_demo <总线路径> <16进制从机地址> <16进制寄存器地址>
sudo ./i2c_demo /dev/i2c-3 0x50 0x00
```

```cpp
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/i2c-dev.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(int argc, char* argv[]) {
    if (argc < 4) {
        std::cerr << "用法: sudo ./i2c_demo <总线设备> <从机地址(如0x50)> <寄存器(如0x00)>\n";
        return 1;
    }

    const char* bus_path = argv[1];
    int slave_addr = static_cast<int>(std::strtol(argv[2], nullptr, 0));
    uint8_t reg_addr = static_cast<uint8_t>(std::strtol(argv[3], nullptr, 0));

    // 1. 打开 I2C 总线
    int fd = ::open(bus_path, O_RDWR);
    if (fd < 0) {
        std::cerr << "open " << bus_path << " 失败: " << std::strerror(errno) << "\n";
        return 1;
    }

    // 2. 通过 ioctl 指定本次通信的目标从机地址
    if (::ioctl(fd, I2C_SLAVE, slave_addr) < 0) {
        std::cerr << "ioctl(I2C_SLAVE) 失败: " << std::strerror(errno) << "\n";
        ::close(fd);
        return 1;
    }
    std::cout << "ioctl 设置从机地址 0x" << std::hex << slave_addr << " 成功\n";

    // 3. 写入寄存器地址，再读回 1 字节
    if (::write(fd, &reg_addr, 1) != 1) {
        std::cerr << "write 寄存器地址失败: " << std::strerror(errno) << "\n";
        ::close(fd);
        return 1;
    }

    uint8_t value = 0;
    if (::read(fd, &value, 1) != 1) {
        std::cerr << "read 寄存器数据失败: " << std::strerror(errno) << "\n";
        ::close(fd);
        return 1;
    }

    std::printf("成功读取! addr=0x%02X, reg=0x%02X, val=0x%02X\n",
                slave_addr, reg_addr, value);
    ::close(fd);
    return 0;
}
```

---

## 第四节：10 分钟轻量小练习（亲眼验证“延迟报错”）

1. **故意填一个不存在的从机地址（如 `0x77`），并挂上 `strace` 透视内核调用**：
   ```bash
   sudo strace -e trace=openat,ioctl,write,read,close ./i2c_demo /dev/i2c-3 0x77 0x00
   ```
   *(若在没有 I2C 设备的 WSL2 上，先记住这一现象；上 RK3588 一跑就能亲眼看到)*：
   - `ioctl(3, I2C_SLAVE, 0x77) = 0`（成功！只是内核记了个数字）
   - `write(3, "\x00", 1) = -1 ENXIO (No such device or address)`（真正发到物理线上没人应答，内核才报 `ENXIO`！）
2. **用 A3 的 RAII 思维顺手检查**：这段 `main()` 里有 3 处失败分支都手动写了 `::close(fd)`。如果把它包成一个简单的 `I2cDevice` 类（成员里用 `FdGuard` 托管 `fd`，提供 `read_reg(uint8_t reg, uint8_t& out)` 方法），以后在项目 E 里就能一行干净复用。
3. **补充知识（记住名字即可）**：少数 I2C 传感器芯片严格要求“写寄存器地址和读数据之间不能有 STOP 信号”，这时不能拆成两次 `write`+`read`，而是用 `::ioctl(fd, I2C_RDWR, &packets)` 把两条消息打包一次发完（原理依然是 `ioctl`）。
