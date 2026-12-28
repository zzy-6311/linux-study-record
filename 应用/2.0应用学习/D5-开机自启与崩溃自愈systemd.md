# D5 教案：开机自启与崩溃自愈 —— `systemd` 服务管理（C++ 版）

> **本课唯一目标**：让你的 C++ 网关程序像真正的工业设备软件一样——**通电开机自动运行、半夜崩溃 3 秒内自动复活、手动停止秒级干净退出**，并学会用 `systemctl` 和 `journalctl` 管服务、查日志。

---

## 第一节：这一课干什么？（为什么不能靠终端 `./app &` 跑程序？）

开发调试时你在 SSH 终端里跑 `./app`，一旦关掉 SSH 窗口、或者设备重启、或者程序半夜意外崩溃，它就彻底停摆了。
在现代 Linux（如 RK3588 的 Debian 13 和开启 systemd 的 WSL2）上，管后台守护进程的标准大管家叫 **`systemd`**——你只需要写一个十几行的纯文本 **`.service` 配置文件** 放进 `/etc/systemd/system/`，它就会替你全权包办：
- **开机自启**（等网络等依赖就绪后自动启动你的程序）；
- **崩溃自愈**（一旦进程异常退出或被 `kill -9`，等 3 秒自动重新拉起）；
- **日志托管**（自动收集你的 `std::cout` / `std::cerr` 输出，随时按时间翻查）；
- **优雅停机**（`systemctl stop` 时先发 **`SIGTERM`** 信号，等你自己清理完资源再退出）。

---

## 第二节：新语法说明书（`.service` 三段结构 + 常用命令）

### 1. 标准 `.service` 文件逐行说明书
配置文件路径固定为 `/etc/systemd/system/<服务名>.service`（比如 `my_gw.service`），永远只有 **3 段**：

```ini
[Unit]
Description=RK3588 Edge Gateway Demo       # 给人看的一句话描述
After=network.target                     # 启动顺序：等网络服务就绪后再启动我
# 如果你的程序依赖 MQTT Broker，还可写成：After=network.target mosquitto.service

[Service]
Type=simple                              # 最常用：前台直接运行的普通程序
ExecStart=/home/youyou/study/d5/gw_demo  # 【必须写绝对路径！】你的可执行程序位置
WorkingDirectory=/home/youyou/study/d5   # 程序启动时的工作目录（方便找相对路径配置）
Restart=always                           # 【崩溃自愈核心】不管因何退出都自动重启（也常用 on-failure）
RestartSec=3                             # 重启前等待 3 秒（防止程序启动就崩时疯狂刷屏占满 CPU）

[Install]
WantedBy=multi-user.target               # 固定写法：表示系统正常启动到多用户命令行/桌面模式时自启
```

### 2. `systemctl` 与 `journalctl` 必备命令速查
```bash
sudo systemctl daemon-reload       # 【每次修改 .service 文件后必敲！】让 systemd 重新读取配置
sudo systemctl start my_gw         # 立即启动服务
sudo systemctl stop my_gw          # 停止服务（会给进程发 SIGTERM 信号）
sudo systemctl restart my_gw       # 重启服务
sudo systemctl enable my_gw        # 设置开机自启（取消自启用 disable）
sudo systemctl status my_gw        # 查看当前状态（running / failed / PID / 启动次数）
sudo journalctl -u my_gw -f        # 实时滚动查看该服务的输出日志（按 Ctrl+C 退出查看）
```
*(若在 WSL2 敲 `systemctl` 提示 `System has not been booted with systemd`，直接在 RK3588 Debian 13 上做本课实验即可，或在 WSL2 的 `/etc/wsl.conf` 里加上 `[boot]\nsystemd=true` 后重启 WSL。)*

---

## 第三节：完整实验 —— 带优雅停机与实时日志的守护小程序

> **一个超坑的实战细节（90% 新手都会踩）**：
> 在终端里直接跑 `./gw_demo` 时，`"\n"` 会立刻打印；但被 `systemd` 托管后，`stdout` 变成管道，C++ 默认会开启 **4KB 全缓冲**——如果不加 **`std::endl`**（或 `std::flush`），你在 `journalctl` 里**半天看不到任何日志**！

保存为 `gw_demo.cpp`，编译：`g++ -std=c++17 -Wall -Wextra gw_demo.cpp -o gw_demo`

```cpp
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>
#include <unistd.h>

volatile std::sig_atomic_t g_quit = 0;

// 必须同时接管 SIGTERM（systemctl stop 发的就是它！）和 SIGINT（Ctrl+C）
void handle_signal(int /*sig*/) {
    g_quit = 1;
}

int main() {
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGINT, handle_signal);

    // 注意：使用 std::endl 自动刷新输出缓冲区，确保 journalctl 实时看到日志！
    std::cout << "[启动] gw_demo 运行中, PID=" << ::getpid() << std::endl;

    int tick = 0;
    while (!g_quit) {
        std::cout << "[心跳] tick=" << ++tick << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }

    // 收到 SIGTERM 后，在这里安全停止子线程、关 fd、unlink .sock 文件
    std::cout << "[退出] 收到 SIGTERM，已完成清理并优雅退出!" << std::endl;
    return 0;
}
```

### 部署与实测 3 步曲
*(先把 `.service` 里的 `ExecStart` 和 `WorkingDirectory` 改成你电脑/板子上 `gw_demo` 的真实绝对路径！)*
```bash
# 1. 创建并加载服务
sudo nano /etc/systemd/system/my_gw.service
sudo systemctl daemon-reload
sudo systemctl start my_gw

# 2. 开另一个终端盯紧实时日志
sudo journalctl -u my_gw -f
```

1. **验证优雅停机**：运行 `time sudo systemctl stop my_gw` → 因为接管了 `SIGTERM`，**不到 2 秒就干净退出**，日志里清晰打印 `收到 SIGTERM，已完成清理并优雅退出!`。
2. **验证崩溃自愈**：重新 `sudo systemctl start my_gw`，然后模拟程序半夜崩溃：
   ```bash
   sudo kill -9 $(pidof gw_demo)
   ```
   盯着 `journalctl -u my_gw -f` 日志终端——**正好 3 秒后，一个全新 PID 的 `gw_demo` 自动复活继续打心跳！**

---

## 第四节：模块 D 收官小练习

1. **亲眼体验“忽略或卡住不响应 `SIGTERM`”会怎样**：
   - 如果把 `std::signal(SIGTERM, handle_signal);` 直接删掉，系统默认会**立刻强杀进程**（日志里看不到那句 `已完成清理并优雅退出!`）；
   - 如果进程忽略了 `SIGTERM`（例如 `std::signal(SIGTERM, SIG_IGN);`）或者某个线程死锁没退出，`sudo systemctl stop my_gw` 就会**卡死转圈整整 90 秒**，最后才被 `systemd` 用 `SIGKILL` 强杀！
   - 所以工业程序必须**接管 `SIGTERM` 置 `g_quit = 1` 并确保主循环和子线程都能秒级响应退出**。
2. **认识 `Restart=always` vs `Restart=on-failure`**：
   - 上面实验里我们用 `Restart=always`，意思是哪怕 `systemctl stop` 是你手动停的，systemd 不会重启它；但如果**程序自己 `return 0;` 正常退出**，它也会被拉起。
   - 如果希望“**正常 `return 0` 不重启，异常崩溃或 `kill -9` 才重启**”，改成 **`Restart=on-failure`** 即可。
3. **清理测试服务（不想留着开机一直跑时）**：
   ```bash
   sudo systemctl stop my_gw
   sudo systemctl disable my_gw
   sudo rm /etc/systemd/system/my_gw.service && sudo systemctl daemon-reload
   ```
