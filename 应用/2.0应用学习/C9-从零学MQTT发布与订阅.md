# C9 教案：从零学 MQTT 发布与订阅（命令行 + C++ 收发 JSON）

> **本课目标**：从零认识物联网最核心的通信协议 **MQTT**（Broker、Topic、发布/订阅、QoS、遗嘱消息），先用 2 条终端命令亲手玩通收发，再用简洁的 `libmosquitto` + C8 学过的 `nlohmann/json` 写出一个能上报状态、接收远程指令、并在 `kill -9` 异常掉线时自动发遗嘱告警的 C++ 物联网客户端。

---

## 第一节：MQTT 到底是个什么东西？（4 个核心词）

C1～C7 学的 TCP 是“点对点”直连。但如果有 100 台 RK3588 设备、10 个手机 App 和 1 个后台，大家互相记 IP 直连会乱成一团。
**MQTT** 引入了一个统一的中间人——**Broker（消息驿站，默认端口 `1883`）**，所有设备和手机都只连这一个 Broker，通过“频道名”互相通信：

```text
RK3588 网关 ---(Publish 发布到 status)---> [ MQTT Broker (1883) ] ---(转发)---> 手机App / 后台 (Subscribe 订阅 status)
RK3588 网关 <--(转发)--------------------- [ MQTT Broker (1883) ] <---(Publish 发布到 cmd)--- 手机App / 后台
```

只需记住 **4 个词**：
1. **Topic（主题频道）**：像文件路径一样的字符串，比如 `gateway/rk3588/status`（上报状态）、`gateway/rk3588/cmd`（下发控制指令）。订阅时支持通配符 **`#`**（比如 `gateway/rk3588/#` 表示监听它下面所有子主题）。
2. **Publish（发布）与 Subscribe（订阅）**：往某个 Topic 发消息叫发布；告诉 Broker“这个 Topic 有消息就推给我”叫订阅。
3. **QoS（送达保障等级）**：`0`＝发了不管（最快，适合高频温度上报）；`1`＝至少送达一次（有确认重传，适合开关控制指令）；`2`＝恰好一次（最慢，嵌入式极少用）。
4. **Last Will（遗嘱消息）**：设备连上 Broker 时提前留一张“遗嘱”（比如：`gateway/rk3588/online` → `{"online":false}`）。如果设备**突然拔电源或被 `kill -9` 强杀**，Broker 发现心跳超时后会自动替它把遗嘱发出去告警！

---

## 第二节：先别写代码！2 条命令把 MQTT 玩通

### 1. 一键安装 Broker、命令行工具与 C/C++ 开发库（WSL2 和 RK3588 Debian 13 通用）
```bash
sudo apt update && sudo apt install -y mosquitto mosquitto-clients libmosquitto-dev
```
启动本地 Broker（如果 WSL 没开 systemd，直接开一个终端前台跑 `mosquitto -v` 就能亲眼看到每条连接日志，非常直观；或者 `sudo service mosquitto start`）：
```bash
mosquitto -v
```

### 2. 开 2 个新终端体验发布与订阅
- **终端 1（扮演云端后台，订阅所有网关频道）**：
  ```bash
  mosquitto_sub -h 127.0.0.1 -t "gateway/rk3588/#" -v
  ```
  *(`-h` 指定 Broker IP，`-t` 指定主题，`-v` 打印消息时顺便显示主题名)*
- **终端 2（扮演开发板，发布一条 JSON 状态）**：
  ```bash
  mosquitto_pub -h 127.0.0.1 -t "gateway/rk3588/status" -m '{"temp":46.5}'
  ```
立刻看终端 1：瞬间弹出了 `gateway/rk3588/status {"temp":46.5}`！

---

## 第三节：`libmosquitto` C++ 语法说明书 + 完整收发 JSON 实验

头文件 `#include <mosquitto.h>`，编译时加 **`-lmosquitto`**。核心只有 **6 个函数**：
```cpp
mosquitto_lib_init();                                       // 1. 程序开头初始化一次库
mosquitto* m = mosquitto_new("rk3588_client", true, nullptr); // 2. 创建客户端实例(ID, clean_session, 用户指针)
mosquitto_will_set(m, "topic", len, payload, 1, false);     // 3. 连接前设置遗嘱消息(QoS=1)
mosquitto_message_callback_set(m, on_message);              // 4. 注册“收到订阅消息时”的回调函数
mosquitto_connect(m, "127.0.0.1", 1883, 10);                // 5. 连接 Broker (心跳间隔 10 秒)
mosquitto_loop_start(m);                                    // 6. 开启库自带的后台收发与心跳线程！
// 之后随时调用：
mosquitto_subscribe(m, nullptr, "gateway/rk3588/cmd", 1);   // 订阅主题
mosquitto_publish(m, nullptr, "gateway/rk3588/status", len, str, 0, false); // 发布消息
```

保存为 `mqtt_demo.cpp`，编译运行（先确保 `mosquitto -v` 和终端 1 的 `mosquitto_sub` 都开着）：
```bash
g++ -std=c++17 -Wall -Wextra -g mqtt_demo.cpp -o mqtt_demo -lmosquitto && ./mqtt_demo
```

```cpp
#include <chrono>
#include <csignal>
#include <iostream>
#include <mosquitto.h>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>

using json = nlohmann::json;

volatile std::sig_atomic_t g_quit = 0;
void on_sig(int) { g_quit = 1; }

// 收到订阅消息时，libmosquitto 的后台线程会自动调用这个回调！
void on_message(mosquitto* /*m*/, void* /*userdata*/, const mosquitto_message* msg) {
    if (!msg->payload || msg->payloadlen <= 0) return;
    std::string raw(static_cast<const char*>(msg->payload), static_cast<size_t>(msg->payloadlen));
    std::cout << "\n[收到远程指令] 主题=" << msg->topic << ", 内容=" << raw << "\n";

    // 用 C8 学过的防御性解析，防止云端发畸形 JSON 把网关炸崩！
    json obj = json::parse(raw, nullptr, false);
    if (obj.is_discarded() || !obj.is_object()) {
        std::cout << "  -> [拦截] 非法 JSON，已安全丢弃!\n";
        return;
    }
    if (obj.contains("period_ms") && obj["period_ms"].is_number_integer()) {
        std::cout << "  -> [执行] 调整采样周期为 " << obj["period_ms"].get<int>() << " ms\n";
    }
}

int main() {
    std::signal(SIGINT, on_sig);
    mosquitto_lib_init();

    mosquitto* client = mosquitto_new("rk3588_gw_01", true, nullptr);
    mosquitto_message_callback_set(client, on_message);

    // 设置遗嘱：如果本进程异常断电或被 kill -9，Broker 会自动发这条离线告警！
    std::string will_msg = R"({"online":false,"reason":"unexpected_lost"})";
    mosquitto_will_set(client, "gateway/rk3588/online",
                       static_cast<int>(will_msg.size()), will_msg.c_str(), 1, false);

    if (mosquitto_connect(client, "127.0.0.1", 1883, 6) != MOSQ_ERR_SUCCESS) {
        std::cerr << "连接 Broker 失败，请先启动 mosquitto！\n";
        return 1;
    }
    mosquitto_loop_start(client); // 启动后台网络收发线程
    mosquitto_subscribe(client, nullptr, "gateway/rk3588/cmd", 1);

    std::cout << "[网关 MQTT 已上线] 每 2 秒上报状态（按 Ctrl+C 正常退出）...\n";
    int seq = 0;
    while (!g_quit) {
        json st{{"device", "rk3588"}, {"seq", ++seq}, {"temp", 46.5}};
        std::string payload = st.dump();
        mosquitto_publish(client, nullptr, "gateway/rk3588/status",
                          static_cast<int>(payload.size()), payload.c_str(), 0, false);
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }

    // 正常断开：不会触发遗嘱消息！
    mosquitto_disconnect(client);
    mosquitto_loop_stop(client, false);
    mosquitto_destroy(client);
    mosquitto_lib_cleanup();
    std::cout << "[网关已优雅下线]\n";
    return 0;
}
```

### 动手验证 3 个超直观的现象
1. **看上报**：运行 `./mqtt_demo`，在 `mosquitto_sub` 终端里每 2 秒看到一条网关 JSON 状态。
2. **远程下发控制 + 畸形攻击测试**：
   - 发正常指令：`mosquitto_pub -h 127.0.0.1 -t "gateway/rk3588/cmd" -m '{"period_ms":500}'`
   - 发垃圾字符串：`mosquitto_pub -h 127.0.0.1 -t "gateway/rk3588/cmd" -m '{bad_json'` → 亲眼看到程序稳稳拦截不崩溃！
3. **亲眼验证遗嘱消息（对比正常退出 vs 强杀）**：
   - 按 **Ctrl+C** 正常退出 `./mqtt_demo` → `mosquitto_sub` **不会**收到遗嘱；
   - 重新运行 `./mqtt_demo`，另开终端执行 **`kill -9 $(pidof mqtt_demo)`** 模拟突然断电 → 约 6～9 秒后，`mosquitto_sub` 终端瞬间弹出 `gateway/rk3588/online {"online":false,"reason":"unexpected_lost"}`！

---

## 第四节：模块 C 收官小练习

在 `mqtt_demo.cpp` 的基础上做两个实用小改造：
1. 把采样周期 `2000ms` 改成一个 **`std::atomic<int> g_period_ms{2000};`**（B2 学的原子变量，因为 `on_message` 在后台线程写它、主线程读它！），当你在终端用 `mosquitto_pub` 发 `{"period_ms":500}` 时，网关的上报频率**立刻从 2 秒加速到 0.5 秒**！
2. 顺手加上 `std::signal(SIGTERM, on_sig);`，并把 `C8` 练习里写的 `parse_gpio_cmd` 接进 `on_message`，让它同时支持调节采样周期和解析 GPIO 开关指令。
