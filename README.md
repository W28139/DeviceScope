# DeviceScope

基于 **C++20 + Qt 6** 的跨平台设备监控与调试工作站。项目包含一个桌面客户端和一个设备模拟器，通过自定义二进制 TCP 协议通信，覆盖实时遥测、控制命令、报警、历史数据、日志和故障注入的完整链路。

> 项目状态：P0 功能已完成。Linux 下构建、测试和 DEB 打包均已验证；Windows 构建与 ZIP 打包脚本已提供，尚未实机验证。

## 功能概览

- **二进制协议**：22 字节固定报文头、CRC32 校验、1 MiB 负载上限、支持粘包/半包/坏包重同步的流式解包。
- **设备模拟器**：可配置频率的遥测生成（正弦 + 噪声）、命令处理、带滞回的过温报警、命令行故障注入。
- **桌面客户端**：连接管理、实时监控、控制面板、报警、历史查询与 CSV 导出、运行日志。
- **可靠通信**：2 秒心跳、6 秒假死检测、命令 3 秒超时、指数退避自动重连（手动断开不重连）。
- **有界队列**：UI 和存储各用一条独立队列，满时丢弃最旧遥测并计数，保证内存有界。
- **数据持久化**：SQLite（WAL）批量事务写入，启动时清理 7 天前数据，支持分页查询与 CSV 导出。
- **可观测性**：分类日志同时输出控制台和滚动文件，客户端内可实时筛选查看。
- **测试**：11 个 CTest 套件，含真实进程级故障集成测试和 5 分钟稳定性测试。

## 架构

![DeviceScope 架构](assets/images/architecture.svg)

- **主线程（UI）**：`MainWindow` + `NetworkClient` 门面，每 50 ms 批量刷新，表格保留最近 200 条；
- **网络线程**：`ConnectionWorker` 独占 socket，负责握手、心跳、解包、命令超时和重连；
- **存储线程**：`StorageWorker` 使用独立 SQLite 连接，500 行或 1 秒单事务提交；
- **模拟器进程**：`SimulatorServer` 为每个连接创建 `SimulatorSession`，`DeviceModel` 生成遥测和报警；
- **有界队列**：UI 队列容量 4096、存储队列 8192，满时丢最旧遥测；报警和命令不经过可丢弃队列。

线程模型、连接/遥测/命令时序、重连状态机和故障注入位置详见
[架构文档](ARCHITECTURE.md)。

## 快速开始

### 环境要求

- CMake 3.25+（`CMakePresets.json` 使用 version 6）
- 支持 C++20 的编译器：GCC 11+、Clang 14+ 或 MSVC 19.29+
- Qt 6.4+：Core、Widgets、Network、Sql、Test
- Ninja

Ubuntu / WSL2（Ubuntu 24.04）：

```bash
sudo apt install build-essential cmake ninja-build \
    qt6-base-dev qt6-base-dev-tools libqt6sql6-sqlite
```

### 构建与测试

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug -j
ctest --preset linux-debug --output-on-failure
```

产物位于 `build/linux-debug/bin/`。

### 启动

终端 1，启动模拟器（默认监听 `127.0.0.1:9000`，10 Hz）：

```bash
./build/linux-debug/bin/devicescope-simulator --rate 10
```

终端 2，启动客户端：

```bash
./build/linux-debug/bin/devicescope-client
```

在顶部连接栏确认地址和端口后点击「连接」。连接成功后可看到实时遥测和当前值；在控制面板发送启动/停止/复位命令（停止和复位需确认）；模拟器运行一段时间后温度超过 40 ℃ 会触发报警，回落到 30 ℃ 以下自动清除。

## 客户端

| 页面 | 内容 |
|---|---|
| 实时监控 | 当前温度/压力/转速/设备状态、最近 200 条遥测、收包与丢弃统计；控制按钮和命令历史（requestId、状态、端到端延迟） |
| 报警 | 活动报警（raise/clear 实时增删）与历史报警，按等级着色，按 alarmId 去重 |
| 历史 | 按时间范围分页查询（每页 100/1000 条），导出当前页 UTF-8 BOM CSV |
| 日志 | `app.*` 分类日志实时显示，可按级别和文本过滤 |

命令行参数：

| 参数 | 说明 |
|---|---|
| `--db <path>` | 数据库路径，默认 `QStandardPaths::AppDataLocation/devicescope.db` |
| `--log-level <level>` | `debug / info / warning / critical`，默认 `info`；`debug` 额外输出报文十六进制（最多 128 字节） |

数据库使用 WAL 模式，写入按 500 行或 1 秒批量单事务提交，启动时删除 7 天前的遥测。日志写入 `AppDataLocation/logs/app.log`，超过 5 MB 滚动并保留 `app.log.1`。

## 模拟器

| 参数 | 说明 |
|---|---|
| `--host <address>` | 监听地址，默认 `127.0.0.1` |
| `--port <port>` | 监听端口，默认 `9000`；`0` 表示随机端口并打印 `LISTENING <port>` |
| `--rate <hz>` | 遥测频率，默认 10 Hz，范围 1–1000 |
| `--seed <n>` | 随机噪声种子，默认 1，便于复现 |
| `--log-level <level>` | 模拟器日志级别，默认 `info` |
| `--fault <spec>` | 故障注入，可重复使用 |

设备在 Idle 状态下温度恒为 25 ℃、转速为 0；执行 START 后按 20 秒周期在 25±20 ℃ 波动，转速按 7 秒周期在 1500±300 rpm 波动。温度超过 40 ℃ 产生报警，低于 30 ℃ 清除（滞回避免抖动）。

### 故障注入

故障默认只作用于握手完成后的业务帧，HELLO 响应不受影响，模拟器本身不会崩溃：

| 参数 | 现象 |
|---|---|
| `--fault delay=<ms>` | 每个业务帧延迟发送，可用于触发命令 3 秒超时 |
| `--fault split=<n>` | 每个出站帧拆成 n 段发送，客户端应能正确重组 |
| `--fault crc=<n>` | 接下来 n 个业务帧负载 CRC 被破坏，客户端丢弃坏包后继续 |
| `--fault drop=<n>` | 接下来 n 个业务帧被丢弃 |
| `--fault disconnect` | 握手成功后主动断开，触发客户端自动重连 |
| `--fault oversize` | 握手后发送一次长度字段超限的报文头，客户端按致命流错误断开 |
| `--fault alarm=cycle` | 握手后立即产生报警，1 秒后清除 |

示例：

```bash
./build/linux-debug/bin/devicescope-simulator --port 0 --rate 50 \
    --fault split=4 --fault crc=3
```

## 协议

详细字段与编解码规则见 [docs/protocol.md](docs/protocol.md)，核心约定：

- 魔数 `0x4453`（`"DS"`），版本 1，所有多字节字段使用大端序；
- 报文头固定 22 字节：Magic + Version + Type + Flags + RequestId + PayloadLength + HeaderCrc + PayloadCrc；
- CRC32 使用 IEEE 多项式 `0xEDB88320`，Header CRC 覆盖前 14 字节，Payload CRC 覆盖完整负载；
- 单包负载上限 1 MiB，超限按致命错误断开；字符串为 `u16 长度 + UTF-8`；
- 支持 HELLO、HEARTBEAT、TELEMETRY、COMMAND、COMMAND_ACK、ALARM、ERROR 七类消息。

`StreamDecoder` 处理半包、粘包、非法魔数重同步、版本不支持、长度超限和 CRC 错误，并统计收包数、坏包数、丢弃字节和缓冲大小。

## 测试

```bash
ctest --preset linux-debug --output-on-failure
```

| 套件 | 覆盖内容 |
|---|---|
| `proto_codec` / `proto_stream` | 编解码往返、边界值、1 字节分片、粘包、坏包重同步、超长包 |
| `simulator` | 握手、心跳、命令、遥测速率、报警滞回 |
| `client_network` | 连接循环、ACK 匹配、命令超时、假死检测、自动重连、迟到 ACK |
| `telemetry_queue` | 有界队列、满时丢弃最旧、并发写入 |
| `storage` / `history` | 建表与迁移、批量写入、分页查询、CSV |
| `logging` | 文件滚动、级别过滤、多线程写入 |
| `integration` | QProcess 启动真实模拟器，覆盖握手、遥测、命令、超时、断线、CRC、拆包、超长包、报警、落库查询 |
| `stability_smoke` | 100 Hz 运行 5 秒冒烟 |

集成测试单独连续运行 10 次全部通过。完整 5 分钟稳定性测试：

```bash
./build/linux-debug/bin/devicescope-stability --seconds 300 --rate 100 --csv stability.csv
```

实测（Ubuntu 24.04 / Qt 6.4.2 / g++ 13.3.0）：100.4 Hz 共 29980 条遥测全部落盘，UI 与存储丢弃均为 0，RSS 稳定在约 20.2 MB，无断线重连。原始采样见 [docs/stability.csv](docs/stability.csv)，完整环境与结果见 [docs/test-report.md](docs/test-report.md)。

## 打包

### Linux（DEB）

```bash
cmake --preset linux-release
cmake --build --preset linux-release -j
cpack --preset linux-release
```

产物为 `build/linux-release/devicescope_0.1.0_amd64.deb`，包含两个可执行文件、桌面入口、README 和协议文档；依赖由 `dpkg-shlibdeps` 自动生成，并补充 SQLite 运行时插件 `libqt6sql6-sqlite`。

```bash
sudo apt install ./build/linux-release/devicescope_0.1.0_amd64.deb
devicescope-client
devicescope-simulator --port 9000
```

### Windows（ZIP）

在 **Developer PowerShell for VS 2022** 中安装 Qt 6.4.x（MSVC 套件）、CMake 和 Ninja，并设置 `QTDIR`：

```powershell
$env:QTDIR = "C:\Qt\6.4.2\msvc2019_64"
cmake --preset windows-release
cmake --build --preset windows-release
cpack --preset windows-release
```

`cpack` 安装阶段调用 `windeployqt` 收集 Qt 运行库和插件，产物为 `build/windows-release/devicescope-0.1.0-windows.zip`，解压后可直接运行 `devicescope-client.exe`。


## 目录结构

```text
.
├── CMakeLists.txt
├── CMakePresets.json        # linux/windows 的 configure/build/test/package 预设
├── LICENSE
├── cmake/                   # 编译警告等 CMake 模块
├── proto/                   # 协议库：常量、CRC32、编解码、流式解包
├── simulator/               # 设备模拟器与故障注入
├── client/
│   └── src/
│       ├── app/             # 入口与命令行参数
│       ├── core/            # 遥测有界队列、日志分类与滚动
│       ├── network/         # 网络线程、状态机、请求匹配、重连
│       ├── storage/         # SQLite 写入线程与历史只读查询
│       └── ui/              # 主窗口与各页面
├── tests/                   # 单元、集成、稳定性测试
├── docs/                    # 协议、测试报告与稳定性原始数据
├── assets/                  # 架构/时序图（SVG/PNG）与生成脚本
├── ARCHITECTURE.md          # 线程模型、时序图、状态机
└── packaging/               # Linux 桌面入口
```

## 已知限制

- 趋势图和交互式故障控制台未实现；
- 客户端一次只连接一个设备，不支持多设备并发；
- SQLite 使用单写入线程，适合单设备场景，未做多设备写入扩展。