# DeviceScope

基于 C++20 和 Qt 6 的跨平台设备监控与调试工作站。

项目由两个可执行程序组成：

- **DeviceScope Client**：Qt Widgets 桌面客户端，负责连接、遥测展示、控制命令、报警、历史数据和日志；
- **Device Simulator**：设备模拟器，负责生成遥测、响应命令、产生报警和注入故障。

当前进度：**步骤 14（稳定性与性能测试）**。客户端可连接模拟器并完成 HELLO 握手；支持 2 秒心跳、6 秒无报文判定假死、命令 3 秒超时、指数退避自动重连（手动断开不重连）。网络线程将有界队列中的遥测批量交给 UI，实时监控页以 50 ms 刷新当前值与最近 200 条记录，并显示收包/丢弃统计；控制面板支持启动/停止/复位（停止与复位需确认），命令状态由 requestId 驱动，展示发送中/成功/被拒绝/失败/超时、端到端延迟和命令历史。报警页按 alarmId 去重，活动报警表随 raise/clear 增删，历史表保留事件、按等级着色，并写入运行日志。遥测、报警和命令记录批量写入 SQLite（WAL，500 行或 1 秒单事务），启动时清理 7 天前的遥测；历史页按时间范围分页查询遥测（每页 100/1000 条），可导出当前页 CSV。运行日志按 `app.net / app.proto / app.db / app.ui` 分类，同时输出到控制台和 `AppDataLocation/logs/app.log`，超过 5 MB 滚动并保留 `app.log.1`；日志页实时显示日志，支持按级别和文本过滤。模拟器支持命令行故障注入（延迟、拆包、CRC 错误、丢包、断线、超长包、强制报警），集成测试通过 QProcess 启动真实模拟器覆盖上述异常场景；稳定性程序以 100 Hz 运行 5 分钟并采集 RSS、数据库大小与收包/丢弃计数。

## 文档

- [开发计划](docs/DeviceScope-开发计划.md)：定位、范围、架构、协议、测试与最终验收标准；
- [开发步骤](docs/DeviceScope-开发步骤.md)：按依赖顺序排列的 17 个开发步骤及每步验收标准；
- [协议定义](docs/protocol.md)：报文格式、CRC32、消息类型与负载布局。

## 环境要求

- CMake 3.21 或更高；
- 支持 C++20 的编译器：GCC 11+、Clang 14+ 或 MSVC 19.29+；
- Qt 6.4 或更高，至少包含 Core、Widgets、Network、Sql、Test 模块；
- Ninja（推荐）；
- Linux 桌面环境或 WSL2 + WSLg；Windows 使用 Qt MSVC/MinGW 套件。

Ubuntu / WSL2 (Ubuntu 24.04) 安装命令：

```bash
sudo apt install build-essential cmake ninja-build \
    qt6-base-dev qt6-base-dev-tools libqt6sql6-sqlite
```

## 构建

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug -j
```

构建产物位于 `build/linux-debug/bin/`。

Release 构建：

```bash
cmake --preset linux-release
cmake --build --preset linux-release -j
```

## 运行

启动模拟器（默认监听 `127.0.0.1:9000`）：

```bash
./build/linux-debug/bin/devicescope-simulator --host 127.0.0.1 --port 9000 --rate 10
```

可选参数：

- `--rate <hz>`：遥测频率，默认 10 Hz；
- `--seed <n>`：随机噪声种子，默认 1，便于复现；
- `--log-level <level>`：`debug`、`info`、`warning`、`critical`，默认 `info`；
- `--port 0`：由系统分配随机端口，启动后向 stdout 打印 `LISTENING <port>`，供集成测试解析。

### 故障注入

`--fault` 可重复使用，所有故障只影响握手完成后的业务帧（HELLO 响应除外），模拟器本身保持运行：

| 参数 | 现象 |
|---|---|
| `--fault delay=<ms>` | 每个业务帧延迟发送，可用于触发命令 3 秒超时 |
| `--fault split=<n>` | 每个出站帧拆成 n 段发送，客户端应能正确重组 |
| `--fault crc=<n>` | 接下来 n 个业务帧负载 CRC 被破坏，客户端丢弃坏包后继续 |
| `--fault drop=<n>` | 接下来 n 个业务帧被丢弃 |
| `--fault disconnect` | 握手成功后主动断开，触发客户端自动重连 |
| `--fault oversize` | 握手后发送一次长度字段超限的报文头，客户端按致命流错误断开 |
| `--fault alarm=cycle` | 握手后立即产生报警，1 秒后清除 |

示例：`./build/linux-debug/bin/devicescope-simulator --port 0 --rate 50 --fault split=4 --fault crc=3`

模拟器现在按 DeviceScope 协议通信（不再回显任意文本），可用测试套件验证：

```bash
ctest --preset linux-debug -R simulator --output-on-failure
```

启动客户端：

```bash
./build/linux-debug/bin/devicescope-client
```

在顶部连接栏确认地址和端口（默认 `127.0.0.1:9000`），点击「连接」。连接成功后状态栏显示设备信息和收包数。数据库默认位于 `QStandardPaths::AppDataLocation/devicescope.db`，可用 `--db <path>` 指定；「历史」页在断开状态下也可查询。

客户端可选参数：

- `--log-level <level>`：`debug`、`info`、`warning`、`critical`，默认 `info`；`debug` 额外输出每帧头部摘要和最多 128 字节的十六进制报文。

日志文件默认位于 `QStandardPaths::AppDataLocation/logs/app.log`，控制台同时输出；文件超过 5 MB 时滚动为 `app.log.1`。「日志」页实时显示 `app.*` 分类日志，可按级别和分类/消息文本过滤。

## 测试

```bash
ctest --preset linux-debug --output-on-failure
```

- `integration`：QProcess 启动真实模拟器，覆盖握手、遥测、命令、超时、断线重连、CRC 错误、拆包、超长包、报警和落库查询；
- `stability_smoke`：稳定性程序跑 5 秒冒烟，确认 100 Hz 下收包和落库正常。

完整 5 分钟稳定性测试（输出 CSV，不进入默认 CTest）：

```bash
./build/linux-debug/bin/devicescope-stability --seconds 300 --rate 100 --csv stability.csv
```

测试环境与实测结果见 [docs/test-report.md](docs/test-report.md)。

## 目录结构

```text
.
├── CMakeLists.txt
├── CMakePresets.json
├── cmake/                  # 编译选项等 CMake 模块
├── proto/                  # 协议库：报文头、CRC32、消息编解码与流式解包
│   ├── include/devicescope/protocol/
│   └── src/
├── simulator/              # 设备模拟器（协议服务）
│   └── src/
├── client/                 # Qt 客户端
│   └── src/
│       ├── app/
│       ├── core/           # 遥测有界队列、日志分类与文件滚动
│       ├── network/        # 连接线程、状态机、HELLO 握手
│       ├── storage/        # SQLite 写入线程与历史只读查询
│       └── ui/
└── tests/                  # 单元测试与集成测试
```

## Windows 构建说明

步骤 15 会完成 Windows 构建与打包的完整验证。当前阶段只要求：

1. 安装 Qt 6.4+（MSVC 2019/2022 或 MinGW）和 CMake；
2. 使用 Qt 提供的 CMake 或设置 `CMAKE_PREFIX_PATH` 指向 Qt 安装目录；
3. 执行与 Linux 相同的 CMake 配置和构建命令。

## 许可

项目代码使用 MIT License。Qt 依赖遵循其 LGPLv3 许可要求。