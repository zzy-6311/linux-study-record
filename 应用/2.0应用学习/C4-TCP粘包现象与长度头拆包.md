# C4 教案：TCP 粘包现象、`tcpdump` 抓包与长度头拆包（C++ 版）

> **本课目标**：亲眼看懂为什么 TCP 会把多次 `send` 粘成一坨（以及把一次长 `send` 拆成两半），学会用 **`tcpdump`** 抓包看真实字节流，并掌握嵌入式/网关最标准的解法——**“2 字节长度头 + 接收缓冲状态机”**。

---

## 第一节：为什么会出现“粘包”和“拆包”？

前面 C1、C2 我们都是一问一答发 1 条收 1 条，所以没暴露问题。但如果客户端一口气连续调用 5 次 `::send(fd, "[MSG]", 5, MSG_NOSIGNAL)`，服务端调一次 `::recv` 往往会直接收到 25 个字节：`[MSG][MSG][MSG][MSG][MSG]`！

**根本原因只有一句话**：TCP 在内核里是一根**没有消息边界的字节流水管**。
- 你往水管里倒 5 杯水，对面接水时只看到一股水流，**内核根本不知道你当初是分几次倒的**。
- **粘包**：多次小 `send` 被操作系统合并在一起发出，对面一次 `recv` 全收到了。
- **拆包（半包）**：一次大 `send`（比如 4000 字节）超过了网卡单包上限（约 1460 字节），被拆成几段发过来，对面第一次 `recv` 只拿到前半截！

---

## 第二节：动手复现粘包，并用 `tcpdump` 抓包看真相

### 1. 抓包神器 `tcpdump` 说明书
在终端敲这条命令，就能直接透视本机 `8888` 端口上真实飞过的每一个字节：
```bash
sudo tcpdump -i lo -nn -X port 8888
```
- `-i lo`：监听本机回环网卡（`127.0.0.1` 走的网卡；如果以后在 RK3588 上抓网口，把 `lo` 换成 `eth0` 或 `any`）
- `-nn`：直接打印数字 IP 和端口号
- `-X`：同时以**十六进制**和 **ASCII 字符**打印出每一个字节
- `port 8888`：只过滤 8888 端口的流量

### 2. 20 行复现代码 `sticky_client.cpp`
编译：`g++ -std=c++17 -Wall -Wextra sticky_client.cpp -o sticky_client`

```cpp
#include <arpa/inet.h>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8888);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) return 1;

    // 连续快速调用 5 次 send，每次只发 5 个字节 "[MSG]"
    const char* msg = "[MSG]";
    for (int i = 0; i < 5; ++i) {
        ::send(fd, msg, std::strlen(msg), MSG_NOSIGNAL);
    }
    std::cout << "已连续发送 5 条消息\n";
    ::close(fd);
    return 0;
}
```
**运行验证**：
1. 终端 1 开启抓包：`sudo tcpdump -i lo -nn -X port 8888`
2. 终端 2 启动你在 C2 写的回显服务端 `./server`（把收到的字节数 `n` 和内容打出来）
3. 终端 3 运行 `./sticky_client`

你会亲眼看到：客户端明明 `send` 了 5 次，但终端 2 很可能只触发了 **1 次 `recv` 就收到 25 字节**，终端 1 的 `tcpdump` 里也能清楚看到这 5 条 `[MSG]` 被挤在了同一个 TCP 数据包里！

---

## 第三节：工业级标准解法 —— “2 字节大端长度头 + 接收缓存”

既然 TCP 不帮你划分边界，我们就在每条消息前面**自己贴一个“2 字节的大端序长度标签”**（正好用上 A1 学过的字节序移位！）：

```text
+--------------------+-----------------------------+
| 2 字节大端长度 L   |         L 字节真实内容       |
+--------------------+-----------------------------+
例：发 "Hello" (5字节) -> [0x00, 0x05] ['H','e','l','l','o']
```

**接收端拆包的核心逻辑（维护一个 `std::vector<uint8_t> buf_` 蓄水池）**：
每次 `::recv` 收到一批零碎字节，不管是粘在一起还是半截，统一按下面 4 步处理：
1. **先全倒进蓄水池**：把新收到的字节全部追加到 `buf_` 末尾。
2. **用 `while (true)` 循环切包**（因为水池里可能同时粘着好几条完整消息！）：
   - 如果 `buf_.size() < 2`：连 2 字节长度头都没凑齐 → `break` 等下次 `recv`。
   - 拼出长度：`uint16_t body_len = (buf_[0] << 8) | buf_[1];`
   - **安全防护**：如果 `body_len > kMaxPayload`（比如对方发了畸形包谎称长度 60000）→ 立刻报错清空，防止内存被撑爆。
   - 如果 `buf_.size() < 2 + body_len`：消息内容还没收齐（半包）→ `break` 等下次 `recv`。
3. **切出完整一帧**：取出 `buf_[2]` 到 `buf_[2 + body_len]` 交给业务处理！
4. **移出已处理字节**：`buf_.erase(buf_.begin(), buf_.begin() + 2 + body_len);`，然后继续 `while` 循环检查后面还有没有粘着下一条！

---

## 第四节：扎实手写练习 —— 补全 `FrameParser` 拆包类

新建 `c4_handwrite.cpp`，补全下面 `FrameParser` 的 **`pack`（打包）** 和 **`feed`（流式拆包）** 两个函数，然后用底部的测试 `main()` 一次性验证**粘包、逐字节极端拆包、超长非法帧防护**三大场景！

```cpp
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

class FrameParser {
public:
    static constexpr uint16_t kMaxPayload = 1024;

    // 1. 你来写封包函数：把 payload 打包成 [高8位长度, 低8位长度, payload所有字节]
    static std::vector<uint8_t> pack(const std::string& payload) {
        std::vector<uint8_t> out;
        uint16_t len = static_cast<uint16_t>(payload.size());
        // 提示：
        // out.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        // out.push_back(static_cast<uint8_t>(len & 0xFF));
        // out.insert(out.end(), payload.begin(), payload.end());
        return out;
    }

    // 2. 你来写流式拆包函数：
    //    ① buf_.insert(buf_.end(), data, data + len); 把新到的字节追加进蓄水池
    //    ② while (true) 循环按第三节的 4 个条件切出所有完整帧：
    //       - 切出一帧字符串：std::string msg(buf_.begin() + 2, buf_.begin() + 2 + body_len);
    //       - 调用 on_frame(msg);
    //       - 用 buf_.erase(...) 删掉已处理的 2 + body_len 字节
    bool feed(const uint8_t* data, size_t len,
              const std::function<void(const std::string&)>& on_frame) {
        // ...
        return true;
    }

private:
    std::vector<uint8_t> buf_;
};

int main() {
    FrameParser parser;
    std::vector<std::string> got;
    auto on_msg = [&](const std::string& s) { got.push_back(s); };

    // 测试 1：粘包（把 2 条消息拼成一整坨，一次性喂进去）
    auto f1 = FrameParser::pack("Hello");
    auto f2 = FrameParser::pack("RK3588_Gateway");
    std::vector<uint8_t> glued = f1;
    glued.insert(glued.end(), f2.begin(), f2.end());

    assert(parser.feed(glued.data(), glued.size(), on_msg));
    assert(got.size() == 2);
    assert(got[0] == "Hello" && got[1] == "RK3588_Gateway");

    // 测试 2：极端拆包（每次只喂 1 个字节进来，模拟最碎的网络包！）
    got.clear();
    auto f3 = FrameParser::pack("ByteByByte");
    for (uint8_t b : f3) {
        assert(parser.feed(&b, 1, on_msg));
    }
    assert(got.size() == 1 && got[0] == "ByteByByte");

    // 测试 3：恶意超长帧防护（长度头 0x1388 = 5000 > kMaxPayload）
    uint8_t bad_hdr[2] = {0x13, 0x88};
    assert(!parser.feed(bad_hdr, 2, on_msg));

    std::cout << "[PASS] C4 粘包/拆包状态机全部测试通过!\n";
    return 0;
}
```
编译验证命令：
```bash
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined c4_handwrite.cpp -o c4_handwrite && ./c4_handwrite
```
