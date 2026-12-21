# C8 教案：从零学 C++ JSON 与防御性解析（`nlohmann/json`）

> **本课唯一目标**：**不掺杂任何网络代码**，纯在本地从零学会 C++ 最常用的 JSON 库 `nlohmann/json`——掌握怎么组装 JSON 字符串、以及如何用**不抛异常的防御性写法**解析外部发来的任意畸形/残缺 JSON 而不崩溃。

---

## 第一节：这一课干什么？（为什么物联网普遍用 JSON？）

前面 C4 我们写过二进制协议帧（紧凑省流量），但当嵌入式网关要和**手机 App、网页后台、云平台（MQTT）**对接时，大家几乎都用人类一眼能看懂的 **JSON** 文本格式：
```json
{"device": "rk3588", "temp": 46.5, "online": true, "pins": [1, 2]}
```
它最大的好处是**跨语言、易扩展**——以后往里新加一个字段，旧版本程序也能照常解析，不会像二进制那样错位。

### 安装 `nlohmann/json`（只需一条命令，纯头文件库，编译不用加 `-l`！）
```bash
sudo apt update && sudo apt install -y nlohmann-json3-dev
```

---

## 第二节：`nlohmann/json` 从零语法说明书（记住 5 个动作就够了）

头文件与别名：
```cpp
#include <nlohmann/json.hpp>
using json = nlohmann::json; // 起个短名字，写起来省事
```

### 1. 组装 JSON 对象（像给数组赋值一样直观）
```cpp
json j;
j["device"] = "rk3588";        // 字符串
j["temp"]   = 46.5;            // 浮点数
j["period"] = 100;             // 整数
j["online"] = true;            // 布尔值
j["nested"] = {{"led", 1}};    // 嵌套子对象
```

### 2. 转成 `std::string` 准备发出去（序列化）
```cpp
std::string compact = j.dump();  // 紧凑单行字符串（发网络/MQTT 用它！）
std::string pretty  = j.dump(2); // 带 2 空格缩进的多行字符串（打印调试用它！）
```

### 3. 【核心保命写法】不抛异常解析字符串（反序列化）
**千万不要直接写 `json obj = json::parse(raw);`！** 如果外部发来一句少了个大括号的垃圾字符串 `"{bad"`，默认 `parse` 会直接抛出 C++ 异常把整个网关程序炸崩！
**嵌入式标准写法（第 3 个参数传 `false` 关闭异常）**：
```cpp
json obj = json::parse(raw_str, nullptr, false);
if (obj.is_discarded() || !obj.is_object()) {
    // 解析失败，或者对方发来的不是 {...} 对象（比如发了个纯数字 "123"）-> 安全丢弃！
    return false;
}
```

### 4. 【核心保命写法】安全读取字段（防缺键 + 防类型错乱）
同样**不要直接写 `int ms = obj["ms"];`**（缺字段或对方发成 `"ms": "abc"` 都会直接抛异常崩溃！）。
**正确防御写法**：先检查“键存在 且 类型正确”，再 `.get<类型>()` 取值：
```cpp
if (!obj.contains("ms") || !obj["ms"].is_number_integer()) {
    return false; // 缺字段或类型不对，优雅拒绝！
}
int ms = obj["ms"].get<int>();
```
常用类型检查函数一览：`.is_string()`、`.is_number_integer()`、`.is_number()`（整数或小数）、`.is_boolean()`、`.is_array()`、`.is_object()`。

---

## 第三节：完整本地实验 —— 组装并拦住 3 种畸形 JSON

保存为 `json_demo.cpp`，编译运行（注意不需要任何额外链接参数！）：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined json_demo.cpp -o json_demo && ./json_demo
```

```cpp
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

using json = nlohmann::json;

// 安全解析一条控制指令：期望格式 {"cmd": "set_period", "ms": 200}
bool parse_command(const std::string& raw, std::string& out_cmd, int& out_ms) {
    json obj = json::parse(raw, nullptr, false);
    if (obj.is_discarded() || !obj.is_object()) {
        std::cout << "  [拦截] 不是合法 JSON 对象: " << raw << "\n";
        return false;
    }
    if (!obj.contains("cmd") || !obj["cmd"].is_string()) {
        std::cout << "  [拦截] 缺少字符串字段 cmd\n";
        return false;
    }
    if (!obj.contains("ms") || !obj["ms"].is_number_integer()) {
        std::cout << "  [拦截] 缺少整数字段 ms\n";
        return false;
    }

    out_cmd = obj["cmd"].get<std::string>();
    out_ms  = obj["ms"].get<int>();
    return true;
}

int main() {
    // 1. 组装网关状态并序列化
    json status;
    status["device"] = "rk3588_gw";
    status["cpu_temp"] = 52.3;
    status["dropped"] = 0;
    std::cout << "待上报的 JSON:\n" << status.dump(2) << "\n\n";

    // 2. 测试正常报文 + 3 种常见畸形攻击报文
    std::string samples[] = {
        R"({"cmd":"set_period","ms":200})",     // 正常
        R"({"cmd":"set_period",)",              // 畸形 1：截断残缺
        R"({"cmd":"set_period"})",              // 畸形 2：缺 ms 字段
        R"({"cmd":"set_period","ms":"fast"})",  // 畸形 3：ms 类型错成字符串
    };

    for (const auto& s : samples) {
        std::string cmd;
        int ms = 0;
        if (parse_command(s, cmd, ms)) {
            std::cout << "  [解析成功] cmd=" << cmd << ", ms=" << ms << "\n";
        }
    }
    return 0;
}
```
*(小提示：C++11 的 `R"(...)"` 叫原始字符串字面量，里面写双引号 `"` 不用加一堆反斜杠 `\"`，写测试 JSON 特别爽！)*

---

## 第四节：动手小练习（网关 JSON 编解码 + 边界单测）

新建 `c8_handwrite.cpp`，补全下面两个在以后 C9（MQTT）和项目 E 里直接就能复用的函数，并跑通底部 6 组边界单测：
1. `build_sensor_json(const std::string& dev, double temp, int seq)`：组装 `{"dev": dev, "temp": temp, "seq": seq}` 并返回紧凑的 `.dump()` 字符串。
2. `parse_gpio_cmd(const std::string& raw, GpioCmd& out)`：解析 `{"pin": 12, "high": true}`，要求：
   - 非法 JSON 或非对象返回 `false`；
   - `pin` 必须是整数且满足 `0 <= pin <= 128`；
   - `high` 必须是布尔值；
   - 全部合法才填入 `out` 并返回 `true`。

```cpp
#include <cassert>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

using json = nlohmann::json;

struct GpioCmd {
    int pin = -1;
    bool high = false;
};

// 1. 你来写：组装传感器状态 JSON 并返回紧凑字符串
std::string build_sensor_json(const std::string& dev, double temp, int seq) {
    // ...
    return "";
}

// 2. 你来写：防御性解析 GPIO 控制指令，校验 pin 范围 [0, 128] 与 high 布尔类型
bool parse_gpio_cmd(const std::string& raw, GpioCmd& out) {
    // ...
    return false;
}

int main() {
    // 测试 1：组装后重新解析校验字段
    std::string s = build_sensor_json("rk3588", 48.5, 7);
    json check = json::parse(s, nullptr, false);
    assert(!check.is_discarded() && check["dev"] == "rk3588");
    assert(check["temp"] == 48.5 && check["seq"] == 7);

    // 测试 2：正常 GPIO 指令
    GpioCmd cmd;
    assert(parse_gpio_cmd(R"({"pin":12,"high":true})", cmd));
    assert(cmd.pin == 12 && cmd.high == true);

    // 测试 3：各种畸形/越界输入必须全部安全拦截返回 false（绝不抛异常崩溃！）
    assert(!parse_gpio_cmd("{broken", cmd));
    assert(!parse_gpio_cmd("[1, 2, 3]", cmd));
    assert(!parse_gpio_cmd(R"({"pin":12})", cmd));
    assert(!parse_gpio_cmd(R"({"pin":12,"high":1})", cmd));   // 1 是整数不是 bool！
    assert(!parse_gpio_cmd(R"({"pin":999,"high":false})", cmd)); // 引脚越界

    std::cout << "[PASS] C8 JSON 组装与防御性解析全部测试通过!\n";
    return 0;
}
```
编译验证命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined c8_handwrite.cpp -o c8_handwrite && ./c8_handwrite
```
