# F5 教案：工业协议帧与 CRC16 校验（C++ 版）

> **本课唯一目标**：在 C4“2 字节长度头”的基础上，升级成真正能扛住串口/RS485 电磁干扰的工业协议帧——**`帧头魔数 (0xAA 0x55) + 长度 + 载荷 + CRC16 校验`**，学会算标准 **CRC16（Modbus 版）** 并实现“乱码丢弃重同步 + 错位拦截”。

---

## 第一节：光有 C4 的“长度头”还不够用在哪？

C4 的 `[2B 长度 + 载荷]` 放在本机 TCP 里没问题，但一旦放到**真实工业串口（UART / RS485）**上，立刻会遇到两个新麻烦：
1. **中途接入 / 遇到开机乱码（帧失步）**：设备通电那一瞬间串口线上经常蹦出几个垃圾字节（比如 `0xFE 0x00`），如果接收端直接把前 2 字节当成“长度头”，后面整条数据流就会全部解错位！
2. **电磁干扰导致某 1 个比特翻转**：比如温度字节从 `0x19`（25℃）被电机干扰翻成 `0x59`（89℃）。光看长度依然完全对得上，业务程序会直接当真！

**工业标准解法（给帧穿上“头盔和封条”）**：
```text
+------------------+------------------+------------------+------------------+
| 帧头魔数 (2 字节) | 载荷长度 (2 字节) |  真实载荷 (N 字节) |  CRC16 校验 (2B) |
|   0xAA    0x55   |   大端 uint16_t  |   业务数据/指令   |   大端 uint16_t  |
+------------------+------------------+------------------+------------------+
                     |<-------- 这一段参与 CRC16 计算 -------->|
```
- **帧头魔数 `0xAA 0x55`**：找帧起点用的暗号。不是 `0xAA 0x55` 的垃圾字节直接 1 个个扔掉，直到撞见 `0xAA 0x55` 才开始读长度（自动恢复同步！）。
- **CRC16 校验**：发送端根据“长度 + 载荷”算出一个 16 位“数字指纹”附在末尾；接收端收到后自己也重算一遍——**哪怕中间只翻转了 1 个比特，两个指纹就对不上，立刻整帧丢弃！**

---

## 第二节：CRC16 语法说明书（工业最通用 10 行公式）

你完全不用背多项式推导，工程里直接复用这 **10 行标准 CRC16-Modbus 函数**（明天 **F6 Modbus RTU** 还能直接接着用它！）：

```cpp
#include <cstddef>
#include <cstdint>

// 计算 [data, data + len) 的标准 CRC16-Modbus 校验值
// 国际标准测试向量：输入字符串 "123456789" (9字节) 必定返回 0x4B37！
uint16_t crc16_modbus(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x0001) {
                crc = static_cast<uint16_t>((crc >> 1) ^ 0xA001);
            } else {
                crc = static_cast<uint16_t>(crc >> 1);
            }
        }
    }
    return crc;
}
```

---

## 第三节：完整实验 —— 封包、解包、抗乱码与抓出 1 比特翻转

保存为 `crc_frame_demo.cpp`，编译运行：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined crc_frame_demo.cpp -o crc_frame_demo && ./crc_frame_demo
```

```cpp
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

constexpr uint8_t kMagic0 = 0xAA;
constexpr uint8_t kMagic1 = 0x55;
constexpr uint16_t kMaxPayload = 1024;

uint16_t crc16_modbus(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 0x0001)
                      ? static_cast<uint16_t>((crc >> 1) ^ 0xA001)
                      : static_cast<uint16_t>(crc >> 1);
        }
    }
    return crc;
}

// 打包：[AA 55] [len_hi len_lo] [payload...] [crc_hi crc_lo]
std::vector<uint8_t> pack_frame(const std::string& payload) {
    uint16_t len = static_cast<uint16_t>(payload.size());
    std::vector<uint8_t> frame;
    frame.reserve(6 + len);

    frame.push_back(kMagic0);
    frame.push_back(kMagic1);
    frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
    frame.push_back(static_cast<uint8_t>(len & 0xFF));
    frame.insert(frame.end(), payload.begin(), payload.end());

    // 从偏移 2 开始（长度字段 + 载荷）计算 CRC16
    uint16_t crc = crc16_modbus(frame.data() + 2, 2 + len);
    frame.push_back(static_cast<uint8_t>((crc >> 8) & 0xFF));
    frame.push_back(static_cast<uint8_t>(crc & 0xFF));
    return frame;
}

// 从任意混杂垃圾字节的流中提取有效帧，返回成功提取的条数
int extract_frames(std::vector<uint8_t>& rx, std::vector<std::string>& out_msgs) {
    int count = 0;
    while (true) {
        // 1. 寻找帧头 0xAA 0x55：没找到就丢弃前面的垃圾字节
        if (rx.size() < 2) break;
        if (rx[0] != kMagic0 || rx[1] != kMagic1) {
            rx.erase(rx.begin()); // 往前滑 1 字节继续找！
            continue;
        }
        // 2. 凑够至少 4 字节才能读出长度
        if (rx.size() < 4) break;
        uint16_t len = static_cast<uint16_t>((rx[2] << 8) | rx[3]);
        if (len > kMaxPayload) {
            rx.erase(rx.begin()); // 伪帧头（巧合撞上 AA 55），滑掉 1 字节重找！
            continue;
        }
        // 3. 整帧总长 = 2(帧头) + 2(长度) + len(载荷) + 2(CRC)
        size_t total = 6 + len;
        if (rx.size() < total) break; // 半包，等下次 recv/read

        // 4. 校验 CRC16
        uint16_t expected = static_cast<uint16_t>((rx[4 + len] << 8) | rx[5 + len]);
        uint16_t actual   = crc16_modbus(rx.data() + 2, 2 + len);
        if (actual == expected) {
            out_msgs.emplace_back(rx.begin() + 4, rx.begin() + 4 + len);
            rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(total));
            ++count;
        } else {
            std::cout << "[校验失败] CRC 不匹配，丢弃损坏帧并重新搜头!\n";
            rx.erase(rx.begin()); // 滑 1 字节继续找下一个合法帧头
        }
    }
    return count;
}

int main() {
    // 1. 验证标准测试向量 "123456789" -> 0x4B37
    const char* vec = "123456789";
    assert(crc16_modbus(reinterpret_cast<const uint8_t*>(vec), 9) == 0x4B37);

    // 2. 构造极端测试流：[3字节开机垃圾] + [好帧1] + [被干扰翻转1bit的坏帧] + [好帧2]
    std::vector<uint8_t> stream = {0xFE, 0x00, 0xAA};
    auto good1 = pack_frame("TEMP=46.5");
    auto bad   = pack_frame("TEMP=25.0");
    bad[6] ^= 0x01; // 模拟电磁干扰：仅仅翻转了载荷里的 1 个比特！
    auto good2 = pack_frame("OK");

    stream.insert(stream.end(), good1.begin(), good1.end());
    stream.insert(stream.end(), bad.begin(), bad.end());
    stream.insert(stream.end(), good2.begin(), good2.end());

    // 3. 解析验证：必须自动跳过垃圾、拦截坏帧、精准救回两个好帧！
    std::vector<std::string> msgs;
    extract_frames(stream, msgs);
    assert(msgs.size() == 2);
    assert(msgs[0] == "TEMP=46.5" && msgs[1] == "OK");

    std::cout << "[PASS] F5 工业帧抗乱码重同步 + CRC16 校验拦截全部通过!\n";
    return 0;
}
```

---

## 第四节：10 分钟轻量小练习

1. **故意注释掉 CRC 校验**：把 `if (actual == expected)` 改成 `if (true)` 再跑一遍，观察 `bad` 帧里被翻转的字符（`TEMP=25.0` 变成了 `TELP=25.0`）是如何悄悄混进业务数据的。
2. **思考一个小细节**：为什么 `extract_frames` 在遇到“CRC 校验失败”或“长度超过上限”时，只删掉了 **`rx.erase(rx.begin())`（1 字节）** 而不是整段清空 `rx`？
   *(答案：万一前两个字节 `0xAA 0x55` 只是随机垃圾里**碰巧凑出来的假帧头**，真正的帧头刚好紧跟在第 2 个字节后面！只滑 1 字节就能把后面的真帧完整救回来。)*
