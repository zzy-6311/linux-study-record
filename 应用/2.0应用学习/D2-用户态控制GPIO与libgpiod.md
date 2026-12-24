# D2 教案：用户态控制 GPIO（`libgpiod` C++ 版）

> **本课唯一目标**：不写任何内核驱动，学会在 Linux 用户态先用命令行看清开发板上的 GPIO 控制器与空闲引脚、**核对 `libgpiod` 版本（v1 vs v2 绝不能混写）**，再用现代 C++（`libgpiodcxx`）安全地控制引脚高低电平并读取输入状态。

---

## 第一节：这一课干什么？（`/dev/gpiochip*` 与两条安全铁律）

在 Linux 里，GPIO 引脚统一按“芯片控制器”暴露为 **`/dev/gpiochip0`、`/dev/gpiochip1`...** 这些字符设备文件。一个控制器下通常管着 32 个引脚（编号 `offset = 0 ~ 31`）。

现代 Linux 用户态统一使用 **`libgpiod`** 库（以及配套的命令行工具）来操控这些设备文件。它的好处是**自带 RAII 独占锁**：程序申请了某个引脚，别的程序就不能同时抢它；程序一退出，引脚会自动释放归还内核。

### 动手前必须先遵守两条铁律
1. **【硬件安全铁律】先查空闲引脚，严禁盲写！**
   开发板上很多 GPIO 连着电源管理、Wi-Fi 复位、eMMC 或屏幕背光。写程序翻转电平前，**必须对照开发板原理图/排针丝印，并结合 `gpioinfo` 确认该引脚当前未被内核驱动占用（没有 `used` 标记）**，再接万用表或 LED 模块测试。
2. **【版本铁律】先查板端 `libgpiod` 是 v1 还是 v2！**
   `libgpiod` **1.x**（常见于 Debian 12 / Ubuntu 22.04）和 **2.x**（常见于 Debian 13）的 C++ API **完全不兼容**，AI 很容易把两代写法混在一起导致编译报错。写代码前必须先敲命令确认版本。

---

## 第二节：新工具与语法说明书

### 1. 在 RK3588 上安装工具与 C++ 开发库，并确认版本
```bash
sudo apt update && sudo apt install -y gpiod libgpiod-dev
gpiodetect --version
pkg-config --modversion libgpiodcxx
```
看到 **`v2.x`（如 `2.2.x`）** 就用下面主线的 v2 写法；看到 **`v1.x`（如 `1.6.x`）** 就看第三节末尾的 v1 对照块。

### 2. 先别写代码！3 条命令行摸清板子上的 GPIO
```bash
gpiodetect                 # 1. 列出所有 GPIO 控制器（如 gpiochip0 ~ gpiochip4，各 32 线）
gpioinfo gpiochip1         # 2. 查看 gpiochip1 下每个引脚的名字、是否被占用（consumer）和方向
```
如果找到了一个确认空闲的排针引脚（假设在 `/dev/gpiochip1` 的 `offset = 8`）：
- **v2 命令行先测试输出/输入**：
  ```bash
  gpioset -c gpiochip1 8=1        # 临时拉高 8 号脚（按 Ctrl+C 退出自动释放）
  gpioget -c gpiochip1 8          # 读取 8 号脚当前电平
  ```
- *(如果是 v1：`gpioset gpiochip1 8=1`、`gpioget gpiochip1 8`，没有 `-c`)*。

### 3. `libgpiod` v2 C++ 核心语法说明书（头文件 `<gpiod.hpp>`，编译加 `-lgpiodcxx`）
v2 采用**链式配置请求**的写法，只需记住 4 步：
```cpp
#include <gpiod.hpp>

// ① 打开芯片控制器，发起一个配置请求（RAII：request 离开作用域自动释放引脚！）
auto request = gpiod::chip("/dev/gpiochip1")
    .prepare_request()
    .set_consumer("gpio_demo") // 登记使用者名字（运行期间 gpioinfo 里能直接看到它！）
    .add_line_settings(
        8,                     // 引脚在当前 gpiochip 里的 offset 编号
        gpiod::line_settings()
            .set_direction(gpiod::line::direction::OUTPUT)     // 设为输出（读引脚用 INPUT）
            .set_output_value(gpiod::line::value::INACTIVE)    // 初始电平：INACTIVE=低(0), ACTIVE=高(1)
    )
    .do_request();             // 真正向内核申请锁住该引脚（被占用或权限不足会抛异常）

// ② 修改输出电平：
request.set_value(8, gpiod::line::value::ACTIVE);   // 拉高
request.set_value(8, gpiod::line::value::INACTIVE); // 拉低

// ③ 读取引脚电平（当 direction 设为 INPUT 时）：
gpiod::line::value v = request.get_value(8);
bool is_high = (v == gpiod::line::value::ACTIVE);
```

---

## 第三节：完整实验 —— 周期翻转一个安全空闲 GPIO（C++ 版）

> **注意**：先把代码里的 `chip_path` 和 `line_offset` 改成你用 `gpioinfo` + 排针图确认过的空闲引脚。普通用户若提示 `Permission denied`，运行时加 `sudo ./gpio_demo`。

保存为 `gpio_demo.cpp`，编译运行（**libgpiod v2，适用于 Debian 13**）：
```bash
g++ -std=c++17 -Wall -Wextra gpio_demo.cpp -o gpio_demo $(pkg-config --cflags --libs libgpiodcxx)
sudo ./gpio_demo
```

```cpp
#include <chrono>
#include <csignal>
#include <filesystem>
#include <gpiod.hpp>
#include <iostream>
#include <thread>

volatile std::sig_atomic_t g_quit = 0;
void on_sig(int) { g_quit = 1; }

int main() {
    std::signal(SIGINT, on_sig);
    std::signal(SIGTERM, on_sig);

    // 【必改】换成你通过 gpioinfo + 原理图确认空闲的控制器与 offset！
    const std::filesystem::path chip_path("/dev/gpiochip1");
    constexpr gpiod::line::offset line_offset = 8;

    try {
        auto request = gpiod::chip(chip_path)
            .prepare_request()
            .set_consumer("rk3588_gpio_demo")
            .add_line_settings(
                line_offset,
                gpiod::line_settings()
                    .set_direction(gpiod::line::direction::OUTPUT)
                    .set_output_value(gpiod::line::value::INACTIVE))
            .do_request();

        std::cout << "已申请 " << chip_path << " line " << line_offset
                  << "，每 500ms 翻转一次（Ctrl+C 优雅退出）...\n";

        bool high = false;
        while (!g_quit) {
            high = !high;
            request.set_value(line_offset,
                              high ? gpiod::line::value::ACTIVE : gpiod::line::value::INACTIVE);
            std::cout << "输出电平: " << (high ? "HIGH(1)" : "LOW(0)") << "\n";
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        request.set_value(line_offset, gpiod::line::value::INACTIVE); // 退出前拉低，安全收尾
    } catch (const std::exception& e) {
        std::cerr << "GPIO 操作失败: " << e.what() << "\n";
        return 1;
    }

    std::cout << "已自动释放 GPIO 并退出\n";
    return 0;
}
```

<details>
<summary>如果你的板子/WSL 查出来是 libgpiod v1.x（如 1.6.x），点此展开对应写法</summary>

```cpp
// 编译：g++ -std=c++17 -Wall -Wextra gpio_v1.cpp -o gpio_v1 -lgpiodcxx
#include <gpiod.hpp>
#include <iostream>

int main() {
    gpiod::chip chip("/dev/gpiochip1");
    gpiod::line line = chip.get_line(8);
    line.request({"rk3588_gpio_demo", gpiod::line_request::DIRECTION_OUTPUT, 0}, 0);
    line.set_value(1); // 拉高
    std::cout << "当前电平: " << line.get_value() << "\n";
    // line 离开作用域时自动 release()
    return 0;
}
```
</details>

*(如果你当前在没有真实 GPIO 硬件的 WSL2 里，也可以直接看懂本课语法并记下：`sudo gpioinfo` 查到空闲脚后上 RK3588 一跑即通。)*

---

## 第四节：10 分钟轻量小练习

1. **亲眼验证 RAII 独占锁**：当 `./gpio_demo` 正在运行时，另开一个终端敲 `gpioinfo gpiochip1 | grep "line *8"`（v2 可用 `gpioinfo -c gpiochip1`），你会亲眼看到使用者栏写着 **`"rk3588_gpio_demo"`**；此时如果你再开一个 `./gpio_demo`，它会直接报错 `Device or resource busy`！按 Ctrl+C 退出第一个程序后再查 `gpioinfo`，锁立刻自动消失。
2. **改写一个“读引脚”版本**：把 `direction::OUTPUT` 改成 `direction::INPUT`（删掉 `set_output_value` 和 `set_value`），每 500ms 调用 `request.get_value(line_offset)` 打印引脚当前是高电平还是低电平。
