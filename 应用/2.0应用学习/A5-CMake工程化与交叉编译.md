# A5 教案：CMake 工程化、第三方库与 RK3588 交叉编译（C++ 版）

> **学习目标**：搞懂 C++ 从源码变成可执行文件的 4 个阶段（一眼分清编译报错和链接报错）、学会用 CMake 管理多目录工程、在 CMake 里一键切换 ASan / TSan 检测、引入第三方库，并掌握把程序交叉编译到 RK3588（ARM64）与用 `file`/`readelf` 验证产物的完整流程。
> **本课特点**：全程以实战命令 + 逐行注释的 `CMakeLists.txt` 展开，打通模块 A 到后续模块 B～E 的工程底座。

---

## 第一讲：C++ 编译的 4 个阶段，以及两种最常见报错

平时敲一句 `g++ main.cpp -o app`，其实背后自动依次干了 **4 件事**：

```text
main.cpp  --(1.预处理)-->  main.i   (展开 #include 和 #define)
          --(2.编译)---->  main.s   (检查语法，翻译成汇编指令)
          --(3.汇编)---->  main.o   (生成机器码目标文件，还没把外部函数连起来)
          --(4.链接)---->  app      (把多个 .o 和第三方库拼成最终可执行程序)
```

搞懂这 4 步，以后看到满屏红色报错就能一秒定位问题出在哪：

| 报错关键词 | 出错阶段 | 常见原因 | 怎么修 |
|---|---|---|---|
| `fatal error: xxx.hpp: No such file or directory` | **预处理/编译阶段** | 编译器找不到头文件 | 检查头文件路径有没有加进 `-I`（或 CMake 的 `target_include_directories`） |
| `undefined reference to 'func()'` | **链接阶段** | 头文件里有声明，但没找到函数体实现 | 忘了把对应的 `.cpp` 放进编译列表，或者忘了链接对应的库（`-L` / `-l` 或 `target_link_libraries`） |

---

## 第二讲：多目录工程与基础 `CMakeLists.txt`

当项目有几十个 `.hpp` 和 `.cpp` 时，手敲 `g++ a.cpp b.cpp c.cpp -Iinclude ...` 会极其痛苦。**CMake** 的作用就是：你只写一份 `CMakeLists.txt` 描述“有哪些源码、头文件在哪、用什么标准”，它自动帮你生成构建规则并调用编译器。

假设我们有这样一个最标准的多目录工程：
```text
a5_lab/
├── CMakeLists.txt
├── include/
│   └── math_util.hpp
└── src/
    ├── math_util.cpp
    └── main.cpp
```

### 逐行看懂一份干净的现代 `CMakeLists.txt`
```cmake
cmake_minimum_required(VERSION 3.16)      # 1. 最低 CMake 版本要求
project(a5_lab LANGUAGES CXX)             # 2. 工程名与语言（CXX 代表 C++）

set(CMAKE_CXX_STANDARD 17)                # 3. 强制使用 C++17
set(CMAKE_CXX_STANDARD_REQUIRED ON)       #    如果编译器不支持就报错，不降级

# 4. 生成可执行文件 app，源码列表包含两个 .cpp
add_executable(app
    src/main.cpp
    src/math_util.cpp
)

# 5. 告诉编译器：找头文件时去当前目录的 include/ 文件夹找
target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# 6. 开启严格警告与调试信息（等价于 g++ -Wall -Wextra -g）
target_compile_options(app PRIVATE -Wall -Wextra -g)
```

### 标准编译姿势（Out-of-Source 源外构建）
**永远不要直接在源码目录里运行 `cmake .`**（会把临时文件撒得到处都是），标准做法是建一个专门的 `build/` 目录：
```bash
mkdir -p build && cd build
cmake ..          # 读取上一级目录的 CMakeLists.txt，生成构建系统
cmake --build .   # 真正调用 g++ 编译链接
./app             # 运行生成的程序
```
以后想彻底清理重新编，只需要 `rm -rf build` 即可，源码目录干干净净。

---

## 第三讲：在 CMake 里一键切换 ASan/TSan，以及引入第三方库

### 1. 用 `option` 开关自由切换调试模式
前面我们手动敲 `-fsanitize=address,undefined`，在 CMake 里可以做成两个开关（注意 **ASan 和 TSan 互斥，不能同时打开**）：

```cmake
option(ENABLE_ASAN "Enable AddressSanitizer + UBSan" OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)

if(ENABLE_ASAN AND ENABLE_TSAN)
    message(FATAL_ERROR "ENABLE_ASAN 和 ENABLE_TSAN 不能同时开启！")
endif()

if(ENABLE_ASAN)
    target_compile_options(app PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(app PRIVATE -fsanitize=address,undefined)
elseif(ENABLE_TSAN)
    target_compile_options(app PRIVATE -fsanitize=thread)
    target_link_options(app PRIVATE -fsanitize=thread)
endif()
```
使用时只需要在 `cmake` 命令里传参数即可（不用改代码）：
```bash
cmake -B build-asan -DENABLE_ASAN=ON
cmake --build build-asan
./build-asan/app
```

### 2. 后面 C4 / D2 怎么引入第三方库？
后续课程我们会用到 `nlohmann/json`、`paho-mqtt`、`libgpiod`、`pthread` 等库，CMake 里通常有 3 种接法：
1. **系统标准库（如多线程 `pthread`）**：
   ```cmake
   find_package(Threads REQUIRED)
   target_link_libraries(app PRIVATE Threads::Threads)
   ```
2. **通过 `apt` 装到系统里的 C/C++ 库（如 `libgpiod`）**：用 `PkgConfig` 查找：
   ```cmake
   find_package(PkgConfig REQUIRED)
   pkg_check_modules(GPIOD REQUIRED IMPORTED_TARGET libgpiod)
   target_link_libraries(app PRIVATE PkgConfig::GPIOD)
   ```
3. **纯头文件或开源库自动拉取（如 `nlohmann/json`）**：用 `FetchContent` 自动下载并编译进工程（交叉编译时特别省心，不用提前去板子上折腾装库）。

---

## 第四讲：一套代码怎么编译给 RK3588 跑？（交叉编译与验货）

你的 WSL2 电脑 CPU 是 **x86_64** 架构，而 RK3588 开发板 CPU 是 **ARM64（aarch64）** 架构。直接在 WSL2 上用 `g++` 编出来的 `./app` 拷到板子上会直接报错 `cannot execute binary file: Exec format error`。

解决方式是在 WSL2 上安装 **ARM64 交叉编译器**：
```bash
sudo apt update && sudo apt install -y g++-aarch64-linux-gnu
```

### 1. 写一份工具链文件 `toolchain-rk3588.cmake`
新建一个独立文件 `toolchain-rk3588.cmake`，告诉 CMake 这次不要用本机 `g++`，改用 ARM64 的交叉编译器：
```cmake
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

# 如果后续链接了 RK3588 板端系统里的第三方 .so 库，在这里指定板子根文件系统拷贝路径：
# set(CMAKE_SYSROOT /path/to/rk3588_sysroot)
# set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
# set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
# set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
```

交叉编译命令只需要多传一个 `-DCMAKE_TOOLCHAIN_FILE`（源码和 `CMakeLists.txt` **一行都不用改**）：
```bash
cmake -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=toolchain-rk3588.cmake
cmake --build build-arm64
```

### 2. 拷到板子前，先用 `file` 和 `readelf` 验货
编出 `build-arm64/app` 后，养成习惯先在 WSL2 上查两项：
1. **查 CPU 架构对不对**：
   ```bash
   file build-arm64/app
   ```
   必须看到 **`ARM aarch64`** 字样才算交叉编译成功（如果是 `x86-64` 说明工具链没生效）。
2. **查它依赖哪些动态库（`.so`）**：
   ```bash
   aarch64-linux-gnu-readelf -d build-arm64/app | grep NEEDED
   ```
   这里列出的每一个 `.so`（比如 `libstdc++.so.6`、`libc.so.6`、`libgpiod.so.2`），**RK3588 板子上都必须有对应版本的库**，否则程序在板子上会报 `error while loading shared libraries` 启动失败。

---

## 第五讲：课后循序渐进小练习（自己动手建工程并故意搞破坏）

### 练习 1：搭建 `a5_lab` 多目录 CMake 工程
在 WSL2 里新建目录 `a5_lab`，按第二讲的目录结构放入下面 3 个文件：

- `include/math_util.hpp`：
  ```cpp
  #pragma once
  int add_values(int a, int b);
  ```
- `src/math_util.cpp`：
  ```cpp
  #include "math_util.hpp"
  int add_values(int a, int b) { return a + b; }
  ```
- `src/main.cpp`：
  ```cpp
  #include <iostream>
  #include "math_util.hpp"

  int main() {
      std::cout << "3 + 5 = " << add_values(3, 5) << "\n";
      return 0;
  }
  ```

配上第二、三讲的 `CMakeLists.txt` 和 `toolchain-rk3588.cmake`，依次完成以下 4 步验证：
1. **正常构建运行**：用 `cmake -B build && cmake --build build && ./build/app` 跑通输出 `3 + 5 = 8`。
2. **开启 ASan 构建**：用 `-DENABLE_ASAN=ON` 构建并运行，并在 `main.cpp` 里故意写一句越界代码（比如 `int arr[2]{}; arr[2] = 1;`）确认 ASan 能成功拦住它，测完删掉越界行。
3. **故意制造并分辨两种构建错误**：
   - **破坏 A**：暂时注释掉 `CMakeLists.txt` 里的 `target_include_directories(...)`，重新编译，记录完整的**编译阶段报错**，然后恢复。
   - **破坏 B**：保留头文件目录，但暂时从 `add_executable(...)` 里删掉 `src/math_util.cpp`，重新编译，记录完整的**链接阶段报错（`undefined reference`）**，然后恢复。
4. **交叉编译与验货**：用 `-DCMAKE_TOOLCHAIN_FILE=toolchain-rk3588.cmake` 编出 ARM64 版本，执行 `file` 和 `aarch64-linux-gnu-readelf -d` 确认输出包含 `ARM aarch64` 与依赖的动态库列表（如条件允许，直接 `scp` 传到 RK3588 上 `./app` 跑出 `3 + 5 = 8`）。
