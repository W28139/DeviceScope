# DeviceScope 测试报告

> 本文档记录步骤 13（故障集成测试）与步骤 14（稳定性与性能测试）的实际结果。
> 所有数字来自本机实测，原始 CSV 见 [stability.csv](stability.csv)。

## 1. 测试环境

| 项目 | 值 |
|---|---|
| 操作系统 | Ubuntu 24.04.4 LTS（WSL2，Linux 6.6.87.2-microsoft-standard-WSL2） |
| CPU 核数 | 28 |
| 内存 | 7.6 GiB |
| 编译器 | g++ 13.3.0 |
| CMake | 3.28.3 |
| Qt | 6.4.2（系统包） |
| 构建 | `linux-debug` preset，Ninja |

## 2. 自动化测试

执行命令：

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug -j
ctest --preset linux-debug --output-on-failure
```

结果：11 个测试全部通过。

| 测试 | 覆盖内容 | 结果 |
|---|---|---|
| proto_placeholder / proto_codec / proto_stream | 协议常量、编解码、粘包/拆包与坏包重同步 | 通过 |
| simulator | 握手、心跳、命令、遥测速率、报警滞回 | 通过 |
| client_network | 连接/断开、ACK 匹配、超时、心跳假死、自动重连 | 通过 |
| telemetry_queue | 有界队列、满时丢弃最旧、并发写入 | 通过 |
| storage / history | SQLite 建表、批量写入、分页查询、CSV | 通过 |
| logging | 文件滚动、级别过滤、多线程写入 | 通过 |
| integration | QProcess 启动真实模拟器，覆盖正常链路与 7 类故障注入 | 通过 |
| stability_smoke | 100 Hz 运行 5 秒，收包与落库正常 | 通过 |

集成测试场景（`tests/test_fault_integration.cpp`）：

1. 连接、HELLO 握手、持续遥测、命令 ACK 匹配；
2. `delay=3500`：命令在 3 秒超时，迟到 ACK 不被误匹配；
3. `disconnect`：设备主动断开后客户端进入自动重连；
4. `crc=3`：坏包被丢弃，连接保持并继续接收遥测；
5. `split=4`：拆包后客户端正确重组；
6. `oversize`：长度超限触发致命流错误；
7. `alarm=cycle`：报警产生与清除成对出现、alarmId 一致；
8. 100 Hz 遥测经存储线程批量写入 SQLite，并可通过历史查询接口读回。

集成测试单独连续运行 10 次，10 次全部通过，无随机失败。

## 3. 稳定性与性能测试

命令：

```bash
./build/linux-debug/bin/devicescope-stability --seconds 300 --rate 100 --csv stability.csv
```

方法：单模拟器 + 单客户端，100 Hz 连续运行 5 分钟；每 10 秒采样进程 RSS、数据库文件大小、
收包数、UI 取出数/丢弃数、存储写入数/丢弃数与队列长度，写入 CSV。

### 实测结果

| 指标 | 实测值 |
|---|---|
| 运行时长 | 300 s |
| 遥测频率 | 100 Hz（实测 100.4 Hz） |
| 收到的报文总数 | 30130（其中遥测 29980、心跳响应 150） |
| UI 取出样本 | 29980，丢弃 0 |
| 存储写入行数 | 29980，丢弃 0 |
| 数据库遥测行数 | 29980（与写入完全一致） |
| RSS 起始 / 稳定 / 峰值 | 17.9 MB / 20.2 MB / 20.2 MB |
| 数据库主文件 + WAL | 启动后 0.3 MB 起增长，运行中约 5.4 MB，关闭并合并后 1.4 MB |
| 连接握手 / 连接错误 | 1 次 / 0 次 |

逐 10 秒采样数据见 [stability.csv](stability.csv)。关键观察：

- **内存平稳**：完成预热后 RSS 在 20.2 MB 保持不变，5 分钟内无持续增长。
- **无丢弃**：100 Hz 下 UI 队列和存储队列均未触发丢弃，`ui_dropped` 与 `storage_dropped` 全程为 0。
- **写入一致**：数据库行数与存储写入数完全相等，说明批量事务没有丢行。
- **数据库大小受控**：WAL 定期检查点使文件在约 5 MB 内波动，不会随 30k 行线性膨胀；
  正式运行时再由启动清理保留最近 7 天数据。
- 收包总数比遥测多 150 条：客户端每 2 秒发一次心跳，模拟器原样回显，300 秒正好 150 条。
- 全流程无断线重连、无存储错误。

### 结论

100 Hz 连续运行 5 分钟期间，客户端保持连接稳定，内存无持续增长，UI 与存储均无丢弃，
遥测全部落盘。当前实现满足步骤 14 的验收标准。

## 4. 打包验证（步骤 15）

### Linux DEB

```bash
cmake --preset linux-release
cmake --build --preset linux-release -j
cpack --preset linux-release
```

产物：`build/linux-release/devicescope_0.1.0_amd64.deb`（约 170 KB），内容：

```text
usr/bin/devicescope-client
usr/bin/devicescope-simulator
usr/share/applications/devicescope.desktop
usr/share/doc/DeviceScope/README.md
usr/share/doc/DeviceScope/protocol.md
```

`dpkg-shlibdeps` 自动生成的依赖包含 Qt Core/Gui/Network/Sql/Widgets，并显式补充了
SQLite 运行时插件 `libqt6sql6-sqlite`。将 DEB 解包到临时目录后，用 `env -i` 清空环境变量运行：

- `devicescope-simulator --help` 正常退出；
- `devicescope-client --help` 正常退出；
- 客户端启动后成功打开 `--db` 指定的 SQLite 数据库（日志出现 `storage ready`），
  证明运行包不依赖开发环境。

### Windows ZIP

已添加 `windows-debug` / `windows-release` 预设、CPack ZIP 以及安装阶段调用
`windeployqt` 的脚本；产物为 `devicescope-0.1.0-windows.zip`。

当前开发机为 WSL2 Linux，没有 Windows/MSVC/Qt for Windows 工具链，**Windows 构建与 ZIP
未实机验证**，README 中的 PowerShell 步骤待在有 Windows 环境时执行。