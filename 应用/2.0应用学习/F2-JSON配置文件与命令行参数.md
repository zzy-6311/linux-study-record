# F2 教案：JSON 配置文件与命令行参数（C++ 版）

> **本课唯一目标**：告别把 IP、端口号、串口路径、采样周期写死在 `.cpp` 源码里——学会从外部 **`config.json`** 安全读取配置，并用 **`argc`/`argv`** 支持启动时传参 `--config /etc/gw/prod.json`，做到**改参数永远不用重新编译**。

---

## 第一节：为什么工业程序必须“配置与代码分离”？

前面实验里我们把 `"127.0.0.1"`、`1883`、`"/dev/ttyS3"`、`2000` 全写死在代码里。
但真实部署时：测试环境连 WSL 的 `127.0.0.1`，现场开发板连公司内网 Broker；有的板子接 `/dev/ttyS3`，有的接 `/dev/ttyUSB0`。如果每次改个 IP 都要重新交叉编译传包，工程根本没法维护。

**标准做法（两层覆盖）**：
1. 代码结构体 `AppConfig` 里先写好一份**安全的默认值**；
2. 程序启动时检查命令行有没有传 `--config <路径>`（默认读当前目录的 `config.json`），把文件里的字段逐项安全覆盖进来。

---

## 第二节：新语法说明书（只增 2 个轻量工具）

### 1. 命令行参数：`int main(int argc, char* argv[])`
Linux 运行 `./gw_cfg --config prod.json` 时，操作系统会自动把整条命令按空格切开传进 `main`：
- `argc`（整数）：参数总个数（上面的例子里 **`argc == 3`**）。
- `argv`（字符串数组）：每个参数的内容：
  - `argv[0]` → `"./gw_cfg"`（程序自己）
  - `argv[1]` → `"--config"`
  - `argv[2]` → `"prod.json"`

```cpp
std::string config_path = "config.json"; // 默认配置文件名
for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) { // 必查 i + 1 < argc，防止用户漏写路径导致越界！
        config_path = argv[++i];
    }
}
```

### 2. 用 `std::ifstream` 配合 C8 的 `nlohmann/json` 读文件
头文件 `<fstream>` + `<nlohmann/json.hpp>`：
```cpp
std::ifstream ifs(path);
if (!ifs.is_open()) {
    return false; // 文件不存在或没权限
}
// 直接把文件流交给 C8 学过的关闭异常安全解析！
nlohmann::json obj = nlohmann::json::parse(ifs, nullptr, false);
if (obj.is_discarded() || !obj.is_object()) {
    return false; // JSON 语法写坏了，绝不抛异常崩掉
}
```

---

## 第三节：完整实验 —— 带默认兜底的配置加载器

### 1. 先准备一个 `config.json`
```json
{
  "mqtt_host": "192.168.1.50",
  "mqtt_port": 1883,
  "uart_dev": "/dev/ttyS3",
  "period_ms": 500
}
```

### 2. 完整加载代码 `config_demo.cpp`
编译运行：`g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined config_demo.cpp -o config_demo`

```cpp
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

using json = nlohmann::json;

struct AppConfig {
    std::string mqtt_host = "127.0.0.1";
    int mqtt_port         = 1883;
    std::string uart_dev  = "/dev/ttyS3";
    int period_ms         = 1000;
};

// 安全读取配置文件：缺字段就保留默认值；文件坏了或类型错则返回 false
bool load_config(const std::string& path, AppConfig& cfg) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        std::cerr << "[WARN] 打不开配置文件: " << path << "\n";
        return false;
    }

    json obj = json::parse(ifs, nullptr, false);
    if (obj.is_discarded() || !obj.is_object()) {
        std::cerr << "[ERROR] 配置文件 JSON 格式错误: " << path << "\n";
        return false;
    }

    if (obj.contains("mqtt_host") && obj["mqtt_host"].is_string()) {
        cfg.mqtt_host = obj["mqtt_host"].get<std::string>();
    }
    if (obj.contains("mqtt_port") && obj["mqtt_port"].is_number_integer()) {
        int port = obj["mqtt_port"].get<int>();
        if (port > 0 && port <= 65535) cfg.mqtt_port = port; // 顺手做范围校验！
    }
    if (obj.contains("uart_dev") && obj["uart_dev"].is_string()) {
        cfg.uart_dev = obj["uart_dev"].get<std::string>();
    }
    if (obj.contains("period_ms") && obj["period_ms"].is_number_integer()) {
        int ms = obj["period_ms"].get<int>();
        if (ms >= 50) cfg.period_ms = ms; // 防止误填 0 或负数导致 CPU 死循环狂转
    }
    return true;
}

int main(int argc, char* argv[]) {
    std::string config_path = "config.json";
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "用法: " << argv[0] << " [--config <config.json>]\n";
            return 0;
        }
    }

    AppConfig cfg;
    load_config(config_path, cfg); // 加载失败也会安全保留默认值

    std::cout << "生效配置: host=" << cfg.mqtt_host
              << ", port=" << cfg.mqtt_port
              << ", uart=" << cfg.uart_dev
              << ", period_ms=" << cfg.period_ms << "\n";
    return 0;
}
```

### 动手测试 3 种启动姿势
```bash
./config_demo --help                 # 看帮助说明
./config_demo                        # 默认读当前目录 config.json
./config_demo --config missing.json  # 不存在时打印告警，不崩溃，自动沿用安全默认值
```
*(配合 D5 的 `systemd` 使用时，只需把 `.service` 的 `ExecStart` 写成 `ExecStart=/path/to/gw --config /etc/gw/config.json`，改完配置 `sudo systemctl restart my_gw` 秒生效！)*

---

## 第四节：10 分钟轻量小练习

1. **给 `config.json` 埋 2 个小雷测试防御性**：
   - 把 `"period_ms": 500` 改成 `"period_ms": -10`，运行 `./config_demo`，确认程序**不会被负数拖垮**而是保留安全默认值 `1000`；
   - 删掉一个逗号制造非法 JSON，确认程序打印 `[ERROR]` 且零异常退出。
2. **新增一个命令行开关 `--print-default`**：当用户输入 `./config_demo --print-default` 时，直接把默认 `AppConfig` 序列化成 `dump(2)` 格式打印到屏幕并退出（真实项目里用来快速生成配置模板特别好用！）。
