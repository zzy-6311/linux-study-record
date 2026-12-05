# A2 教案：指针、函数指针、Lambda 与回调架构（C++ 版）

> **学习目标**：搞懂悬空指针与双重释放是怎么产生的、如何用 C++ 函数指针和 `std::function` + Lambda 实现模块解耦、分清 Lambda 值捕获 `[=]` 与引用捕获 `[&]` 的生命周期陷阱，并学会用 `gdb` 的 `bt` / `frame` 定位崩溃现场。
> **本课特点**：全程使用现代 C++（`g++ -std=c++17`），从零逐层讲透，每段代码 15 行左右，逐行拆解。

---

## 第一讲：指针的本质、悬空指针与双重释放

指针本身也是一个变量，只不过它里面存的不是普通数字，而是**另一块内存的地址**。

在 Linux 上用堆内存时，最容易犯的两个错误都和 `delete` 有关：
1. **悬空指针（Dangling Pointer / Use-After-Free）**：内存已经 `delete` 还给系统了，但指针变量里还记着原来的地址，后面又去读写它。
2. **双重释放（Double Free）**：同一块地址连续 `delete` 了两次，直接破坏堆内存管理结构，程序当场崩溃。

### 小实验 1：亲眼看看悬空指针与 ASan 抓现行
保存为 `dangling.cpp`，开启 ASan 编译运行：
```bash
g++ -std=c++17 -g -fsanitize=address dangling.cpp -o dangling && ./dangling
```

```cpp
#include <iostream>

int main() {
    int* p = new int(42); // 申请堆内存并初始化为 42
    std::cout << "释放前: *p = " << *p << "\n";

    delete p;             // 内存已还给系统，但 p 里面依然存着刚才的地址！
    // p = nullptr;       // 漏掉了这一行！

    *p = 99;              // 危险：写入已经释放的内存（Use-After-Free）
    std::cout << "释放后: *p = " << *p << "\n";
    return 0;
}
```

**运行现象**：ASan 会立刻拦截并报红色错误 `ERROR: AddressSanitizer: heap-use-after-free`，明确告诉你：**哪一行写了已释放的内存、这块内存是在哪一行被 `delete` 的、当初又是在哪一行 `new` 的**。

**工程铁律**：`delete p` 之后，**立刻写 `p = nullptr;`**。因为 `delete nullptr` 是安全的（什么都不做），而对空指针解引用会立刻段错误暴露问题，不会悄悄改坏别的内存。

---

## 第二讲：为什么需要函数指针？怎么把模块解耦？

假设你写了一个底层模块专门负责收数据，收到数据后要交给上层业务处理。
- **死板写法**：在底层代码里写死调用 `app_handle_data(val)`。缺点是底层和上层绑死了，以后换个业务就得改底层代码。
- **回调（Callback）写法**：底层不关心上层函数叫什么，它只对外提供一个“注册函数”，让上层把**处理函数的地址（函数指针）**传进来存着；底层收到数据时，直接通过这个地址调用即可。

### C++ 里函数指针怎么写才不头晕？
直接写 `void (*cb)(int)` 很绕，现代 C++ 强烈建议用 **`using` 起别名**：
```cpp
// 定义一种类型叫 EventCallback：它是指向“参数为 int、返回值为 void 的函数”的指针
using EventCallback = void (*)(int value);
```

### 小实验 2：15 行代码跑通函数指针回调
保存为 `func_ptr.cpp`，编译运行：
```bash
g++ -std=c++17 func_ptr.cpp -o func_ptr && ./func_ptr
```

```cpp
#include <iostream>

using EventCallback = void (*)(int value); // 1. 定义回调函数指针类型

EventCallback g_cb = nullptr;              // 2. 底层保存回调地址的变量

void register_callback(EventCallback cb) {
    g_cb = cb;                             // 3. 上层把函数地址注册进来
}

void trigger_event(int data) {
    if (g_cb != nullptr) {                 // 4. 调用前必须判空！
        g_cb(data);                        // 5. 通过函数指针调用上层函数
    }
}

void on_data_ready(int val) {              // 6. 上层自己写的处理函数
    std::cout << "上层收到回调数据: " << val << "\n";
}

int main() {
    register_callback(on_data_ready);      // 注册（函数名本身就是地址）
    trigger_event(100);                    // 模拟底层事件发生
    return 0;
}
```

---

## 第三讲：C++ 的 `std::function` 与 Lambda 捕获陷阱

普通函数指针只能指向“全局/静态函数”，没办法顺便带着函数外面的局部状态一起走。C++ 提供了两件组合工具：
- **`std::function<void(int)>`**：比函数指针更通用的“回调容器”，既能装普通函数，也能装 Lambda 匿名函数。
- **Lambda 表达式**：现场随手写一个匿名函数，格式为 `[捕获列表](参数列表) { 函数体 }`。

### 最致命的坑：`[=]`（值捕获）与 `[&]`（引用捕获）
- **`[=]` 值捕获**：把外部局部变量**复制一份**存进 Lambda 内部，外部变量销毁了也不受影响。
- **`[&]` 引用捕获**：只记下外部局部变量的**内存地址**。如果这个 Lambda 被保存起来，等创建它的函数结束后再执行，那个地址里的局部变量早就销毁了——**瞬间变成悬空指针！**

```text
void setup_callback() {
    int local_id = 77;
    // 错误：用 [&] 记住了栈上 local_id 的地址，并把回调存到了全局 g_cb
    g_cb = [&]() { std::cout << local_id << "\n"; };
} // <- setup_callback 结束！栈上的 local_id 被销毁！

// 之后 main() 调用 g_cb() -> 去读已经销毁的栈地址 -> 数据错乱或崩溃！
```

### 小实验 3：复现 Lambda 引用捕获导致的悬空崩溃
保存为 `lambda_trap.cpp`，编译运行：
```bash
g++ -std=c++17 -g -fsanitize=address lambda_trap.cpp -o lambda_trap && ./lambda_trap
```

```cpp
#include <functional>
#include <iostream>
#include <string>

std::function<void()> g_task;

void register_bad_task() {
    std::string local_msg = "Hello_RK3588_Long_String_Test";
    g_task = [&]() {
        std::cout << "执行任务: " << local_msg << "\n";
    };
} // local_msg 在这里被析构释放

int main() {
    register_bad_task();
    g_task(); // 触发回调：访问已经销毁的 local_msg！
    return 0;
}
```
**运行现象**：ASan 会精准报出 `stack-use-after-scope`（或 `heap-use-after-free`），告诉你 `local_msg` 已经在 `register_bad_task` 结束时销毁了，而 `g_task()` 还在读它。
**修复方法**：把 `[&]` 改成 `[=]`（或 `[local_msg]`），让 Lambda 自己持有一份拷贝。

---

## 第四讲：不用 ASan 时，怎么用 `gdb` 抓崩溃现场？

很多时候板子上跑的程序没开 ASan，直接报了一句 `Segmentation fault (core dumped)` 就退出了。这时必须用 **`gdb`** 查案。

我们把上面 `lambda_trap.cpp` **不加 `-fsanitize=address`**，只加 `-g` 编译，然后用 `gdb` 调试：

```bash
g++ -std=c++17 -g lambda_trap.cpp -o lambda_trap
gdb ./lambda_trap
```

进入 `(gdb)` 交互界面后，记住这 **5 个核心命令**：
1. **`run`**（简写 `r`）：启动程序，等它崩溃停下来。
2. **`bt`**（backtrace）：**最核心命令**！打印从 `main` 到崩溃那一瞬间的完整函数调用栈（从 `#0` 往下排，`#0` 是崩溃最深处）。
3. **`frame <编号>`**（简写 `f 2`）：调用栈里 `#0`、`#1` 往往是 C++ 标准库内部代码，看不懂很正常；用 `f 编号` 切到你自己写的函数那一层。
4. **`print <变量名>`**（简写 `p local_msg`）：查看当前这一层变量的值。
5. **`quit`**（简写 `q`）：退出 `gdb`。

> **动手要求**：现在就用 `gdb ./lambda_trap` 跑一遍，敲 `r` → `bt`，找到你自己代码所在的那一层，切过去看一看。

---

## 第五讲：课后循序渐进小练习（自己动手写）

### 练习 1：用 C++ 写一个“报警阈值触发器”
要求：
1. 用 `using AlarmCb = void (*)(int temp);` 定义回调类型。
2. 写一个 `Notifier` 类（或结构体），里面有私有/成员回调指针 `AlarmCb cb_ = nullptr;` 和阈值 `int threshold_ = 0;`。
3. 提供两个成员函数：`void init(AlarmCb cb, int threshold)` 用来绑定回调和阈值；`void check(int current_temp)` 检查当前温度，如果 `current_temp > threshold_` 且 `cb_ != nullptr`，就触发回调。
4. 在 `main()` 里测试超过阈值时能正常触发回调。

### 练习 2：补全并修复 C++ 回调管理器（关闭 AI 补全手写）
新建 `a2_handwrite.cpp`，补全 `EventBus` 类里的 `subscribe`（注册回调）和 `emit`（触发所有回调）两个函数，并确保下面的 `main()` 在 `-Wall -Wextra -g -fsanitize=address` 下跑通（**注意 `main()` 里模拟了局部对象销毁的场景，请检查注册时怎么捕获才安全**）。

```cpp
#include <cassert>
#include <functional>
#include <iostream>
#include <vector>

class EventBus {
public:
    using Callback = std::function<void(int)>;

    void subscribe(Callback cb) {
        // 你来写：把 cb 存进 callbacks_（注意过滤空回调 if (cb)）
    }

    void emit(int value) {
        // 你来写：遍历 callbacks_，依次调用每个回调
    }

private:
    std::vector<Callback> callbacks_;
};

void register_with_local_offset(EventBus& bus, int& out_sum) {
    int local_offset = 10;
    // 注意：如果这里用 [&] 会捕获已销毁的 local_offset！
    // 请你写出正确的捕获列表：既能安全用到 local_offset，又能把结果加到 out_sum 上
    bus.subscribe([/* 你来写捕获列表 */](int v) {
        out_sum += (v + local_offset);
    });
}

int main() {
    EventBus bus;
    int total = 0;

    bus.subscribe(nullptr); // 测试空回调不会崩溃
    register_with_local_offset(bus, total);

    bus.emit(5);  // 期望 total += (5 + 10) -> 15
    bus.emit(20); // 期望 total += (20 + 10) -> 45

    assert(total == 45);
    std::cout << "[PASS] A2 回调与生命周期测试通过! total=" << total << "\n";
    return 0;
}
```
编译验证命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address a2_handwrite.cpp -o a2_handwrite && ./a2_handwrite
```
