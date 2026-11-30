# DeviceScope 架构

本文档说明进程/线程划分、数据流、协议交互和关键状态机。图片由
[`assets/diagrams/generate.py`](assets/diagrams/generate.py) 生成，修改脚本后执行：

```bash
python3 assets/diagrams/generate.py
```

## 1. 进程与线程模型

![DeviceScope 架构](assets/images/architecture.svg)

系统由两个进程组成，客户端内部有三个线程：

| 线程 / 进程 | 主要对象 | 职责 | 约束 |
|---|---|---|---|
| 主线程（UI） | `MainWindow`、`NetworkClient`、`HistoryRepository` | 界面刷新、用户操作、历史分页查询与导出 | 每 50 ms 最多取 200 条遥测；不直接持有 socket |
| 网络线程（`QThread`） | `ConnectionWorker`、`QTcpSocket`、`StreamDecoder`、定时器 | 连接/握手、收发解包、心跳、命令超时、自动重连 | socket 和定时器在线程启动槽中创建；只做收发和入队 |
| 存储线程（`QThread`） | `StorageWorker`、独立的 `QSqlDatabase` 连接 | 批量写遥测/报警/命令，启动时清理 7 天前数据 | `QSqlDatabase` 不跨线程；单事务批量提交 |
| 模拟器进程 | `SimulatorServer`、`SimulatorSession`、`DeviceModel`、`FaultConfig` | 监听、会话协议处理、遥测生成、报警、故障注入 | 无 GUI，单事件循环；每个连接一个会话 |

跨线程通信只传值类型，通过排队信号/槽投递；两条遥测队列由 `NetworkClient` 持有，内部用 `QMutex` 保护：

- **UI 队列**：容量 4096，满时丢弃最旧样本并计数；
- **存储队列**：容量 8192，满时丢弃最旧样本并计数。

报警和命令不经过可丢弃队列，避免关键事件被遥测挤掉。

## 2. 连接、握手与遥测数据流

![连接与遥测时序](assets/images/sequence-connect.svg)

1. UI 通过 `NetworkClient::connectToHost` 发出跨线程请求；
2. 网络线程建立 TCP 连接并发送 HELLO，收到成功响应后进入 `Connected`；
3. 模拟器按 `--rate` 周期发送 TELEMETRY；
4. 网络线程用 `StreamDecoder` 解出完整帧，把遥测分别写入 UI 队列和存储队列；
5. UI 每 50 ms 批量取数并刷新表格/当前值；存储线程批量取出并落盘；
6. 心跳每 2 秒一次；连续 6 秒没有解出任何报文即判定假死。

## 3. 命令、ACK 与超时

![命令与超时时序](assets/images/sequence-command.svg)

- 发送时分配 `requestId`（从 1 开始，跳过 0），写入 pending 表；
- 100 ms 扫描定时器统一检查超时，默认 3 秒；
- 收到 COMMAND_ACK 后按 `requestId` 匹配，计算端到端延迟并移除；
- 超时后上报 `commandTimedOut`，迟到的 ACK 因找不到匹配项被忽略；
- 断开/重连时所有未完成命令标记为失败。

## 4. 连接状态机

状态共 6 个：`Disconnected`、`Connecting`、`Handshaking`、`Connected`、`Disconnecting`、`Error`。
程序启动后进入 `Disconnected`，其余转移如下：

| 当前状态 | 事件 | 下一状态 |
|---|---|---|
| `Disconnected` | `connectToHost` | `Connecting` |
| `Connecting` | TCP 已连接，发送 HELLO | `Handshaking` |
| `Handshaking` | HELLO 响应 OK | `Connected` |
| `Handshaking` | HELLO 失败或格式错误 | `Error` |
| `Connecting` | 首次连接失败 | `Error` |
| `Connected` | 用户手动断开 | `Disconnecting` |
| `Disconnecting` | socket 关闭 | `Disconnected` |
| `Connected` | 断线 / 协议致命错误 | `Error` |
| `Error` | 自动重连（指数退避） | `Connecting` |
| `Error` | 用户清除 | `Disconnected` |

自动重连退避为 1、2、4、8、16、30 秒封顶，叠加 ±20% 抖动；连接稳定 10 秒后重置计数。
手动断开不会触发重连。

## 5. 存储与历史查询

数据从网络线程到磁盘再到查询界面，路径如下：

1. 网络线程把解出的遥测 `push` 到存储队列（容量 8192）；
2. `StorageWorker` 从队列 `drain` 到内存缓冲；
3. 缓冲累计 500 行，或距首行已积压 1 秒时，开启单个事务批量 `INSERT` 写入 SQLite（WAL）；
4. `HistoryRepository` 通过独立的只读连接做分页查询 / CSV 导出。

- 遥测走存储队列，可丢弃并计数；报警和命令直接投递到存储线程，不丢弃；
- 数据库位于 `QStandardPaths::AppDataLocation/devicescope.db`，可用 `--db` 覆盖；
- 启动时删除 7 天前的遥测；历史页每页最多 1000 行，查询和导出都在 UI 线程同步完成；
- 只读查询使用独立连接，WAL 下可与写入并发。

## 6. 故障注入位置

模拟器的故障全部在 `SimulatorSession::sendFrame` 的出站路径上实现，只作用于握手完成后的业务帧，
HELLO 响应不受影响：

| 故障 | 实现位置 |
|---|---|
| `delay` | `sendFrame` 延迟后调用 `writeBytes` |
| `split` | `writeBytes` 按段写入并 flush |
| `crc` | `sendFrame` 破坏帧尾负载 CRC |
| `drop` | `sendFrame` 直接返回 |
| `disconnect` | 握手成功后定时关闭会话 |
| `oversize` | 首次遥测时手工构造超长长度字段 |
| `alarm=cycle` | 握手后强制 raise，1 秒后 clear |

客户端对上述异常的响应由集成测试 `tests/test_fault_integration.cpp` 覆盖。