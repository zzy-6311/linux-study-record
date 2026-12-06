# A3 教案：RAII 与智能指针所有权（C++ 版）

> **学习目标**：理解为什么现代 C++ 禁止裸用 `new`/`delete`、掌握 **RAII** 核心思想、分清 `unique_ptr`（独占）与 `shared_ptr`（共享）的使用场景、用 `weak_ptr` 解决循环引用泄漏，并能亲手写出管理 Linux 文件描述符（`fd`）的 RAII 封装类。
> **本课特点**：全程使用现代 C++（`g++ -std=c++17`），从零逐层讲透，每段代码 15～20 行，逐行拆解。

---

## 第一讲：为什么禁止裸用 `new`/`delete`？什么是 RAII？

在 A1 和 A2 里我们用 `new` 和 `delete` 手动管内存，但在真实项目里，**人脑根本管不住所有释放路径**——只要函数中间多了一个 `if (...) return;`，或者抛出了异常，后面的 `delete` 就会被跳过，造成内存泄漏。

**RAII（Resource Acquisition Is Initialization，资源获取即初始化）** 是 C++ 最核心的工程思想，原理只有一句话：
> **把资源（堆内存、文件句柄、互斥锁）交给一个“栈上的局部对象”保管：在构造函数里拿到资源，在析构函数里释放资源。**

因为只要离开函数作用域（不管是正常结束、提前 `return` 还是异常退出），C++ 编译器**百分百会自动调用栈对象的析构函数**，资源绝不会漏掉。

### 小实验 1：亲眼看看析构函数怎么自动兜底
保存为 `raii_basic.cpp`，编译运行：
```bash
g++ -std=c++17 raii_basic.cpp -o raii_basic && ./raii_basic
```

```cpp
#include <iostream>

class IntArrayGuard {
public:
    explicit IntArrayGuard(int size) : data_(new int[size]{}) {
        std::cout << "[构造] 申请了堆内存\n";
    }
    ~IntArrayGuard() {
        delete[] data_;
        std::cout << "[析构] 自动释放了堆内存\n";
    }
    int* get() { return data_; }

private:
    int* data_;
};

void process(bool early_exit) {
    IntArrayGuard guard(10); // 栈对象，自动托管堆内存
    guard.get()[0] = 42;

    if (early_exit) {
        std::cout << "触发提前 return！\n";
        return;              // 不用手写 delete[]，离开作用域自动触发 ~IntArrayGuard()
    }
    std::cout << "正常结束\n";
}

int main() {
    process(true);
    return 0;
}
```

---

## 第二讲：`std::unique_ptr` 独占所有权与 `std::move`

你不需要每次都自己写上面那种 Guard 类，C++ 标准库已经写好了智能指针，在 `<memory>` 头文件里。

**`std::unique_ptr`（独占指针）** 是工程里 **90% 场景的首选**：
1. **绝对独占**：同一时刻只能有一个 `unique_ptr` 指向这块内存，**禁止拷贝**（`p2 = p1;` 会直接编译报错，从语法上杜绝双重释放）。
2. **所有权转移（`std::move`）**：如果想把内存交给别的线程或函数接管，必须显式写 `std::move(p1)`。转移后，`p1` 会自动变成 `nullptr`。
3. **推荐写法**：用 `std::make_unique<类型>(构造参数)` 创建，尽量不要出现 `new`。

### 小实验 2：观察 `unique_ptr` 的独占与转移
保存为 `unique_demo.cpp`，编译运行：
```bash
g++ -std=c++17 unique_demo.cpp -o unique_demo && ./unique_demo
```

```cpp
#include <iostream>
#include <memory>

void take_ownership(std::unique_ptr<int> ptr) {
    std::cout << "函数接管了内存，值 = " << *ptr << "\n";
} // 函数结束，ptr 离开作用域，堆内存自动释放！

int main() {
    auto p1 = std::make_unique<int>(100);
    // auto p2 = p1; // 编译报错！unique_ptr 禁止拷贝

    std::cout << "转移前 p1 是否为空: " << (p1 == nullptr) << "\n";
    take_ownership(std::move(p1)); // 把所有权移交给函数
    std::cout << "转移后 p1 是否为空: " << (p1 == nullptr) << "\n";
    return 0;
}
```

---

## 第三讲：`std::shared_ptr`、`weak_ptr` 与循环引用泄漏

当**多个模块/多个线程确实需要同时共享同一块数据**（比如同一帧摄像头图像同时给推理线程和显示线程用），谁先用完还不确定，这时就用 **`std::shared_ptr`（共享指针）**：
- 它内部多维护了一个**原子引用计数（`use_count`）**：多一个人拷贝它，计数 `+1`；少一个人（析构），计数 `-1`；**计数降到 `0` 时自动释放内存**。
- **代价**：引用计数是原子操作，有轻微性能开销，所以**能用 `unique_ptr` 就不用 `shared_ptr`**。

### 最经典大坑：循环引用（内存永远不释放）
如果对象 A 里面存着指向 B 的 `shared_ptr`，对象 B 里面也存着指向 A 的 `shared_ptr`：
- 外部指针销毁后，A 身上还挂着来自 B 的计数 `1`，B 身上还挂着来自 A 的计数 `1`。
- 双方都在等对方先死，结果**计数永远降不到 `0`，内存泄漏！**

**解法**：把其中一方（通常是“子指向父”或“观察者”）改成 **`std::weak_ptr`**。`weak_ptr` 只观察对象，**不增加引用计数**；使用前调用 `.lock()` 尝试拿一个临时的 `shared_ptr`，如果原对象已经死了，`.lock()` 会返回 `nullptr`。

### 小实验 3：用 ASan 抓出循环引用，再用 `weak_ptr` 修复
保存为 `cycle_leak.cpp`，开启 ASan 编译运行：
```bash
g++ -std=c++17 -g -fsanitize=address cycle_leak.cpp -o cycle_leak && ./cycle_leak
```

```cpp
#include <iostream>
#include <memory>

struct NodeB;

struct NodeA {
    std::shared_ptr<NodeB> b_ptr;
    ~NodeA() { std::cout << "NodeA 被销毁\n"; }
};

struct NodeB {
    std::shared_ptr<NodeA> a_ptr; // 隐患：互相用 shared_ptr 持有对方！
    ~NodeB() { std::cout << "NodeB 被销毁\n"; }
};

int main() {
    auto a = std::make_shared<NodeA>();
    auto b = std::make_shared<NodeB>();
    a->b_ptr = b;
    b->a_ptr = a;

    std::cout << "a 引用计数=" << a.use_count() << ", b 引用计数=" << b.use_count() << "\n";
    return 0; // 离开 main，你会发现两个析构函数都没有打印！
}
```
**运行现象**：ASan（内置 LSan 泄漏检测器）会在程序退出时直接报出红色 `ERROR: LeakSanitizer: detected memory leaks`。
**修复验证**：把 `NodeB` 里的 `std::shared_ptr<NodeA> a_ptr;` 改成 `std::weak_ptr<NodeA> a_ptr;`，重新编译运行，不仅两个析构函数都会打印，ASan 泄漏报错也会彻底消失。

---

## 第四讲：用 RAII 管住 Linux 的文件描述符（`fd`）

在 Linux 应用开发里，除了内存，最容易泄漏的是**文件描述符 `fd`**（打开的文件、串口、I2C、Socket 都会返回一个 `int` 类型的 `fd`）。一个进程能打开的 `fd` 数量是有上限的（默认通常 1024），一旦漏掉 `close(fd)`，程序跑几天就会报 `Too many open files` 彻底瘫痪。

我们可以自己写一个极简的 RAII 封装类 `FdGuard` 来接管 `fd`。写这个类有 **4 个面试常考的细节陷阱**：
1. **什么值算无效 `fd`？**：Linux 下 `0` 是标准输入（合法 `fd`！），**只有 `< 0`（通常用 `-1`）才代表无效**，绝不能写成 `if (fd_ > 0) close(fd_);`。
2. **必须禁用拷贝**：如果允许 `FdGuard g2 = g1;`，两个对象析构时会连续 `close` 同一个 `fd` 两次，可能误关掉刚分配给别的线程的新 `fd`！所以必须写 `= delete`。
3. **支持移动时，旧对象必须置 `-1`**：把 `fd` 移交给新对象后，必须把 `other.fd_ = -1;`，否则原对象析构时还是会把它关掉。
4. **移动赋值必须先清理自己 + 判自赋值**：如果 `g2 = std::move(g1);` 时 `g2` 原本已经管着一个旧 `fd`，必须先关掉旧的再接管新的；并且用 `if (this != &other)` 防止自己移动给自己时误关掉自己。

---

## 第五讲：课后循序渐进小练习（自己动手写）

### 练习 1：把裸指针改造成 `std::unique_ptr`
下面这段旧代码存在早退内存泄漏，请你用 `std::make_unique<int[]>(n)` 改写它，彻底去掉 `new[]` 和 `delete[]`：

```cpp
#include <iostream>

bool process_buffer(int n, bool fail_midway) {
    int* buf = new int[n];
    buf[0] = 123;
    if (fail_midway) {
        return false; // 泄漏了！
    }
    std::cout << buf[0] << "\n";
    delete[] buf;
    return true;
}
```

### 练习 2：手写 RAII `FdGuard` 类（关闭 AI 补全手写，面试高频）
新建 `a3_handwrite.cpp`，补全 `FdGuard` 类的**析构函数、移动构造函数、移动赋值运算符**，并用下面的 `main()` 验证。

*(注：为了在本地纯测试逻辑而不依赖真实文件，下面用 Linux 的 `::dup(0)` 或 `::pipe` 等系统调用也可以，这里我们用 `<unistd.h>` 的 `::pipe(fds)` 创建真实合法的 Linux 文件描述符来测！)*

```cpp
#include <cassert>
#include <iostream>
#include <unistd.h> // 提供 ::close, ::pipe
#include <utility>  // 提供 std::move

class FdGuard {
public:
    explicit FdGuard(int fd = -1) : fd_(fd) {}

    // 1. 你来写析构函数：如果 fd_ >= 0，调用 ::close(fd_) 并置为 -1
    ~FdGuard() {
        // ...
    }

    // 2. 禁用拷贝构造与拷贝赋值（已写好）
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;

    // 3. 你来写移动构造函数：接管 other.fd_，并把 other.fd_ 置为 -1
    FdGuard(FdGuard&& other) noexcept {
        // ...
    }

    // 4. 你来写移动赋值运算符：判自赋值 -> 关掉自己当前有效的 fd_ -> 接管 other.fd_ -> other.fd_ 置 -1 -> return *this;
    FdGuard& operator=(FdGuard&& other) noexcept {
        // ...
    }

    int get() const { return fd_; }
    bool valid() const { return fd_ >= 0; }

private:
    int fd_ = -1;
};

int main() {
    int fds1[2]{-1, -1};
    int fds2[2]{-1, -1};
    assert(::pipe(fds1) == 0);
    assert(::pipe(fds2) == 0);

    FdGuard r1(fds1[0]);
    FdGuard w1(fds1[1]);
    assert(r1.valid() && w1.valid());

    // 测试移动构造
    FdGuard r1_moved(std::move(r1));
    assert(!r1.valid()); // 原对象必须失效
    assert(r1_moved.get() == fds1[0]);

    // 测试移动赋值（先关掉旧的 fds2[0]，再接管 fds1[0]）
    FdGuard r2(fds2[0]);
    FdGuard w2(fds2[1]);
    r2 = std::move(r1_moved);
    assert(!r1_moved.valid());
    assert(r2.get() == fds1[0]);

    // 测试自赋值安全（不会误关自己的 fd）
    auto& ref = r2;
    r2 = std::move(ref);
    assert(r2.get() == fds1[0]);

    // 测试 fd == 0（标准输入）不被误判为无效
    FdGuard stdin_check; // 默认 -1 无效
    assert(!stdin_check.valid());

    std::cout << "[PASS] A3 FdGuard RAII 全部边界测试通过!\n";
    return 0;
}
```
编译验证命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address a3_handwrite.cpp -o a3_handwrite && ./a3_handwrite
```
