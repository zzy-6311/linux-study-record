# A4 教案：高频 STL 容器底层与陷阱（C++ 版）

> **学习目标**：彻底搞懂 `std::vector` 连续内存与倍增扩容机制（以及为什么指针/迭代器会突然变野）、分清 `reserve` 与 `resize`、掌握 `std::unordered_map` 哈希桶与 `std::string_view` 零拷贝悬空陷阱，并亲手写出一个支持自动扩容与深拷贝的简易动态数组类。
> **本课特点**：全程使用现代 C++（`g++ -std=c++17`），从零逐层拆解，每段代码 15～20 行。

---

## 第一讲：`std::vector` 底层原理与“指针/迭代器失效”

`std::vector` 本质上就是一段**在堆区连续排列的数组**。它内部只维护 3 个指针（占 24 字节）：
- `start`：指向内存首地址
- `finish`：指向最后一个有效元素的下一个位置（`size = finish - start`）
- `end_of_storage`：指向整块内存的末尾（`capacity = end_of_storage - start`）

### 为什么 `push_back` 会让旧指针/迭代器突然变野？
当 `size == capacity`（空间满）时，你再 `push_back` 一个元素，`vector` 没法在原地往后扩（后面的内存可能被别人占着），它只能做这 **4 步搬家动作**：
1. 在堆上**重新申请一块 2 倍大**的新连续内存；
2. 把旧内存里的元素全部拷贝/移动到新内存；
3. **释放（`delete[]`）旧内存**；
4. 把内部指针指向新内存，放入新元素。

**致命后果**：旧内存已经被彻底释放了！如果你之前保存过旧元素的指针（`int* p = &vec[0];`）或迭代器（`auto it = vec.begin();`），扩容后它还指着被释放的旧地址——**直接变成悬空野指针**！

### 小实验 1：用 ASan 抓出扩容导致的野指针与遍历删除崩溃
保存为 `vec_trap.cpp`，开启 ASan 编译运行：
```bash
g++ -std=c++17 -g -fsanitize=address vec_trap.cpp -o vec_trap && ./vec_trap
```

```cpp
#include <iostream>
#include <vector>

int main() {
    std::vector<int> vec = {10, 20};
    int* p_first = &vec[0]; // 记住第 0 个元素的地址

    std::cout << "扩容前地址: " << p_first << ", capacity=" << vec.capacity() << "\n";

    // 不断插入元素，强迫 vector 发生扩容搬家
    for (int i = 0; i < 10; ++i) {
        vec.push_back(i);
    }

    std::cout << "扩容后新地址: " << &vec[0] << ", capacity=" << vec.capacity() << "\n";
    // 危险：p_first 还指着已经释放的旧堆内存！
    std::cout << "读取旧指针: " << *p_first << "\n";
    return 0;
}
```
**运行现象**：ASan 会立刻拦截并报 `ERROR: AddressSanitizer: heap-use-after-free`，明确告诉你 `*p_first` 读了一块已经被 `push_back` 释放掉的旧内存。

---

## 第二讲：`reserve` vs `resize` —— 高频循环怎么避免频繁搬家？

每次扩容都要“重新申请 + 全部搬家 + 释放旧内存”，在嵌入式高频采集循环里会造成严重的**延迟抖动（Latency Spike）**。只要提前大概知道数据量，就应该用 `reserve()` 一次把坑位占好。

**面试最高频易混点：`reserve` 和 `resize` 到底有什么区别？**
- **`vec.reserve(100)`**：只把**容量（`capacity`）**扩到 100，**不创建元素**，`size()` 依然是 0。不能用 `vec[0]` 访问，只能用 `push_back` 往里塞，塞满 100 个之前**绝对不会扩容搬家**。
- **`vec.resize(100)`**：直接把**元素个数（`size`）**变成 100，自动构造 100 个默认值为 `0` 的元素。此时再 `push_back`，第 1 个新元素会排在下标 `100`（第 101 个位置）！

### 小实验 2：对比未预分配 vs `reserve()` 的搬家次数
保存为 `vec_reserve.cpp`，编译运行：
```bash
g++ -std=c++17 vec_reserve.cpp -o vec_reserve && ./vec_reserve
```

```cpp
#include <iostream>
#include <vector>

int count_reallocations(bool use_reserve) {
    std::vector<int> v;
    if (use_reserve) {
        v.reserve(10000); // 提前预留 10000 个位置
    }
    int realloc_count = 0;
    size_t last_cap = v.capacity();
    for (int i = 0; i < 10000; ++i) {
        v.push_back(i);
        if (v.capacity() != last_cap) {
            ++realloc_count;
            last_cap = v.capacity();
        }
    }
    return realloc_count;
}

int main() {
    std::cout << "不用 reserve 搬家次数: " << count_reallocations(false) << "\n";
    std::cout << "使用 reserve 搬家次数: " << count_reallocations(true) << "\n";
    return 0;
}
```

---

## 第三讲：`std::unordered_map` 哈希桶与 `std::string_view` 悬空陷阱

### 1. `std::unordered_map`（哈希表）
当你需要通过“设备 ID / 字符串指令”快速查找对应配置或回调函数时，优先用 `std::unordered_map`（平均查找时间复杂度 $O(1)$，比红黑树 `std::map` 的 $O(\log N)$ 更快）：
- **底层结构**：内部是一个指针数组（叫“桶” Bucket），用哈希函数把 Key 算成桶的下标；遇到两个不同 Key 算到同一个桶（哈希冲突），就在这个桶下面挂一条链表。
- **同样要 `reserve()`**：当元素太多导致冲突变严重时，它会触发 `rehash`（重新申请更大的桶数组并把所有元素重新算位置），同样会让所有旧迭代器和内部指针短暂卡顿/失效。

### 2. `std::string_view`（C++17 零拷贝利器与大坑）
以前函数参数写 `void parse(const std::string& s)`，如果调用者传的是 `"GET /status"` 这种字面量，C++ 会**临时在堆上构造一个 `std::string` 拷贝**。
C++17 引入 **`std::string_view`**：它只存两个东西——**字符串首地址指针 + 长度**（共 16 字节），**完全不拷贝内存、不申请堆空间**！

**但正因为它不拥有内存，有一个致命陷阱**：绝不能让 `string_view` 指向一个马上要销毁的临时 `std::string`！

### 小实验 3：复现 `string_view` 悬空视图崩溃
保存为 `sv_trap.cpp`，开启 ASan 编译运行：
```bash
g++ -std=c++17 -g -fsanitize=address sv_trap.cpp -o sv_trap && ./sv_trap
```

```cpp
#include <iostream>
#include <string>
#include <string_view>

std::string_view make_bad_view() {
    std::string temp = "RK3588_Long_Sensor_Payload_Data";
    return temp; // 危险！返回了指向局部 string 的视图
} // temp 在这里被销毁，堆内存已释放！

int main() {
    std::string_view sv = make_bad_view();
    std::cout << "读取悬空视图: " << sv << "\n"; // 读到已释放的内存！
    return 0;
}
```
**铁律**：`std::string_view` **最适合作为函数只读入参**（`void parse(std::string_view msg)`），**尽量不要作为函数返回值或长期保存在结构体里**（除非你 100% 确定它指向的是全局字符串字面量）。

---

## 第四讲：自己写一个动态数组，到底难在哪里？（深拷贝陷阱）

很多同学面试手写简易 `vector` 时，最容易漏掉**深拷贝构造函数**：
假设你的类里有一个堆指针 `int* data_`：
- 如果你不自己写拷贝构造函数，C++ 编译器会自动帮你生成一个“**浅拷贝**”（直接把 `data_` 的地址数字复制过去）。
- 结果就是两个对象里的 `data_` 指着**同一块堆内存**！
- 等函数结束两个对象先后析构，就会把同一块内存 **`delete[]` 两次（Double Free）**，当场崩溃！

**工程铁律（三/五法则）**：只要一个类里手动管理了资源（如 `new[]` 出来的 `data_`），就必须自己实现**析构函数、拷贝构造函数、拷贝赋值（或直接 `= delete` 禁用拷贝）**。

---

## 第五讲：课后循序渐进小练习（自己动手写）

### 练习 1：快速区分 `reserve` 与 `resize`（口头/代码自测）
判断下面代码运行后，`v.size()` 和 `v[0]` 分别是什么：
```cpp
std::vector<int> v;
v.reserve(5);
v.push_back(99);
```
如果把 `v.reserve(5)` 改成 `v.resize(5)`，结果又是什么？

### 练习 2：手写简易动态数组 `SimpleIntVector`（关闭 AI 补全）
新建 `a4_handwrite.cpp`，补全 `SimpleIntVector` 类的**析构函数、拷贝构造函数、`reserve`、以及 `push_back`（容量满时按 2 倍扩容，初始容量为 0 时扩为 1）**，并用下方的 `main()` 在 `-Wall -Wextra -g -fsanitize=address,undefined` 下跑通。

```cpp
#include <cassert>
#include <cstddef>
#include <iostream>

class SimpleIntVector {
public:
    SimpleIntVector() = default;

    // 1. 你来写析构函数：释放 data_
    ~SimpleIntVector() {
        // ...
    }

    // 2. 你来写深拷贝构造函数：按 other.size_ 申请独立新内存并逐个拷贝元素
    SimpleIntVector(const SimpleIntVector& other) {
        // ...
    }

    SimpleIntVector& operator=(const SimpleIntVector&) = delete; // 本题暂禁用拷贝赋值

    // 3. 你来写 reserve：如果 new_cap <= cap_ 直接返回；
    //    否则申请 new int[new_cap]、把旧元素搬过去、delete[] 旧 data_、更新指针和 cap_
    void reserve(size_t new_cap) {
        // ...
    }

    // 4. 你来写 push_back：如果 size_ == cap_，先 reserve(cap_ == 0 ? 1 : cap_ * 2)，再写入 val 并 ++size_
    void push_back(int val) {
        // ...
    }

    size_t size() const { return size_; }
    size_t capacity() const { return cap_; }
    int operator[](size_t idx) const { return data_[idx]; }

private:
    int* data_ = nullptr;
    size_t size_ = 0;
    size_t cap_ = 0;
};

int main() {
    SimpleIntVector v1;
    for (int i = 0; i < 10; ++i) {
        v1.push_back(i * 10);
    }
    assert(v1.size() == 10);
    assert(v1.capacity() >= 10);
    assert(v1[9] == 90);

    // 测试深拷贝：v2 修改或析构绝对不能影响 v1（ASan 下严查 Double Free）
    SimpleIntVector v2(v1);
    assert(v2.size() == 10);
    assert(v2[5] == 50);

    // 测试提前 reserve 不会破坏已有数据
    v2.reserve(64);
    assert(v2.capacity() == 64);
    assert(v2.size() == 10);
    assert(v2[5] == 50);

    std::cout << "[PASS] A4 SimpleIntVector 全部边界测试通过!\n";
    return 0;
}
```
编译验证命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined a4_handwrite.cpp -o a4_handwrite && ./a4_handwrite
```
