# 步骤 10 实施计划：SQLite 持久化

> 目标：遥测、报警和命令记录可靠落盘，写入不阻塞 UI。
> 拆分方式：3 个可独立提交的子步骤。

## 关键设计：遥测需要第二条队列

现在 `TelemetryQueue` 是单消费者：`ConnectionWorker::handleTelemetry()` 入队（`ConnectionWorker.cpp:346`），`MainWindow::onTelemetryTick()` 每 50ms 取走（`MainWindow.cpp:393`）。如果让存储线程也去 drain 同一条队列，两边会抢数据，UI 和历史库各拿到一部分。

方案：

- `NetworkClient` 再拥有一条 `TelemetryQueue m_storageTelemetry{8192}`；
- `ConnectionWorker::handleTelemetry()` 把同一条遥测**同时 push 到 UI 队列和存储队列**；
- 存储线程只 drain 自己的队列。`resetSession()` 里只清 UI 队列（`ConnectionWorker.cpp:256`），存储队列不清，避免丢未落盘数据；
- 复用 `TelemetryQueue` 满时丢最旧 + `droppedCount()` 的语义，正好满足“遥测可丢弃并计数”。

不新增每样本信号、不改协议、不动 UI 消费路径。代价是内存多一份样本（8192 条约几百 KB），可忽略。

线程模型沿用现有风格：

```text
UI 线程                      Storage 线程
MainWindow  --信号/队列-->   StorageWorker (QSqlDatabase 只在这里创建和使用)
StorageClient (门面)  --QThread-->
```

存储做成独立静态库 `devicescope_storage`（只依赖 `Qt6::Core`、`Qt6::Sql`、`devicescope_proto`），客户端链接它，测试不用起网络。根 `CMakeLists.txt:31` 已经 find 了 `Qt6::Sql`，只差 target 链接。

---

## 子步骤 10.1：存储骨架、建表与迁移

**目标**：能按指定路径创建数据库、建好三张表和索引，重启不重复建表，线程/连接生命周期正确。

**新增文件**

- `client/src/storage/StorageWorker.h/.cpp`
- `client/src/storage/StorageClient.h/.cpp`
- `client/CMakeLists.txt` 增加 `devicescope_storage` 静态库
- `tests/test_storage.cpp`，注册到 `tests/CMakeLists.txt`

**StorageClient（UI 线程门面）**

```cpp
class StorageClient final : public QObject {
    Q_OBJECT
public:
    explicit StorageClient(const QString &dbPath, TelemetryQueue *queue,
                           QObject *parent = nullptr);
    ~StorageClient() override;                 // 内部调用 shutdown
    void setDeviceId(quint16 deviceId);
    void storeAlarm(const protocol::Alarm &alarm);
    void storeCommand(quint32 requestId, protocol::CommandId commandId,
                      int result, qint64 latencyMs, const QString &message);
    void shutdown();                           // 幂等
signals:
    void storageError(const QString &message);
    void statsChanged(quint64 writtenRows, quint64 droppedRows);
private:
    QThread m_thread;
    StorageWorker *m_worker;
};
```

构造函数里 `new StorageWorker`、`moveToThread`、`connect(&m_thread, &QThread::started, worker, ...)` 后 `start()`。公共方法只 emit 私有信号 / `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`，UI 线程绝不碰 `QSqlDatabase`。

**StorageWorker**

```cpp
public slots:
    void start(const QString &dbPath, TelemetryQueue *queue); // 在存储线程执行
    void setDeviceId(quint16 deviceId);
    void storeAlarm(...);
    void storeCommand(...);
    void flushAndClose();   // 10.2 完善
```

`start()` 内：

1. `QSqlDatabase::isDriverAvailable("QSQLITE")` 检查，失败发 `storageError`；
2. `QDir().mkpath(QFileInfo(dbPath).absolutePath())`；
3. `QSqlDatabase::addDatabase("QSQLITE", 唯一连接名)`，连接名用静态计数拼，避免测试多次实例化冲突；
4. 执行 PRAGMA：`journal_mode=WAL`、`synchronous=NORMAL`、`busy_timeout=3000`；
5. 读取 `schema_version`，为空/0 时在一个事务里建表并写入版本 1；版本 >1 报错；
6. 关闭时 `QSqlQuery` 全部作用域结束 → `db.close()` → `removeDatabase()`。

**表结构**：按原步骤 10 的 SQL 原样建：

```sql
CREATE TABLE schema_version (version INTEGER NOT NULL);

CREATE TABLE telemetry (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id INTEGER NOT NULL,
    ts INTEGER NOT NULL,
    temperature REAL,
    pressure REAL,
    rpm REAL,
    state INTEGER
);
CREATE INDEX idx_telemetry_device_ts ON telemetry(device_id, ts);

CREATE TABLE alarms (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id INTEGER NOT NULL,
    alarm_id INTEGER NOT NULL,
    ts INTEGER NOT NULL,
    code INTEGER,
    severity INTEGER,
    state INTEGER,
    message TEXT
);
CREATE INDEX idx_alarms_device_ts ON alarms(device_id, ts);

CREATE TABLE commands (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id INTEGER NOT NULL,
    ts INTEGER NOT NULL,
    request_id INTEGER NOT NULL,
    command_type INTEGER,
    result INTEGER,
    latency_ms INTEGER,
    message TEXT
);
CREATE INDEX idx_commands_device_ts ON commands(device_id, ts);
```

迁移框架先做到“版本 1 + 顺序执行函数指针/switch”，不写抽象基类。

**路径与命令行**

- 默认 `QStandardPaths::AppDataLocation + "/devicescope.db"`；
- `main.cpp` 加 `QCommandLineParser`，`-d/--db <path>` 覆盖；
- `MainWindow` 构造函数接收 db 路径并转给 `StorageClient`；
- 启动时 `qInfo()` 打出最终路径，便于验收；
- `main.cpp` 已在构造窗口前设置 org/app 名，`AppDataLocation` 可用。

**测试**

- 临时目录建库 → 查 `sqlite_master` 断言三表 + 三索引存在；
- 查 `schema_version` 等于 1；
- 关闭后重新打开不报错、版本仍为 1；
- 关闭时无 “connection still in use” 警告。

**完成标准**：`ctest` 通过，db 文件按 `--db` 指定位置生成。

---

## 子步骤 10.2：遥测批量写入、有界队列与优雅退出

**目标**：100 Hz 遥测下 UI 不卡、队列有界、500 行/1 秒单事务提交、退出刷盘。

**改动**

1. `client/src/network/NetworkClient.h`：新增 `TelemetryQueue m_storageTelemetry{8192};`（声明在 `m_thread` 前）和 `TelemetryQueue *storageTelemetryQueue()`；
2. `client/src/network/ConnectionWorker.h/.cpp`：构造函数多收一个队列指针，`handleTelemetry()` 同时 push 两条；
3. `StorageWorker`：加 100ms `QTimer`（在 `start()` 后于存储线程创建）、`QVector<Telemetry> m_buffer`；
4. `StorageClient`：`shutdown()`；`StorageWorker::flushAndClose()`；
5. `MainWindow`：构造 `StorageClient`，`closeEvent` 里按顺序 `refreshTimer->stop()` → `network->disconnectFromHost()` → `storage->shutdown()`；
6. 状态栏显示 `存储: 写入 N / 丢弃 M`（复用 `statsChanged`）。

**批量逻辑**

- 每 100ms drain 最多 2000 条，追加到 `m_buffer`；
- `m_buffer.size() >= 500` 立即 flush；否则满 1 秒且非空也 flush；
- flush 时 `db.transaction()` + 预编译 `INSERT` 循环 `exec()` + `commit()`；失败 `rollback()` 并 `storageError`；
- 每次 flush 后 emit `statsChanged(writtenRows, queue->droppedCount())`；
- 计时用 `QElapsedTimer`，不使用 UI 线程的定时器。

**退出**

- `flushAndClose()`：停 timer → 循环 drain 到空（设最大轮数防死循环）→ flush 剩余 buffer → close/removeDatabase → `thread()->quit()`；
- UI 侧 `invokeMethod(worker, "flushAndClose", Qt::QueuedConnection)` 后 `m_thread.wait(5000)`；超时记录警告，析构不能销毁仍在运行的线程；
- `shutdown()` 幂等，析构函数兜底。

**测试**

- 直接往存储队列 push 1200 条 → 等 `statsChanged`/`QTRY_VERIFY` → 查询行数为 1200；
- 小容量队列（如 10）push 20 条 → 行数 10、`droppedCount=10`；
- push 若干条后立刻 `shutdown()` → 重开库行数完整（刷盘验证）；
- 用例用 `QTEST_GUILESS_MAIN` + `QTemporaryDir`。

**完成标准**

- 运行 1 分钟，`telemetry` 行数 ≈ 监听到的样本数，差值能由存储丢弃计数解释；
- 代码里不存在每条遥测单独 `commit()`；
- 关闭窗口不卡死、不丢已入队数据；
- `kill -9` 后库能打开（WAL 恢复），这是手工验收项。

---

## 子步骤 10.3：报警与命令落盘

**目标**：报警产生/清除、命令终态都落盘，重启后能查到上一轮记录。

**接线点（都在 `MainWindow.cpp`）**

1. 握手回调（`:144`）：除更新标签外，保存 `m_deviceId` 并 `m_storage->setDeviceId(deviceId)`；
2. `onAlarmReceived()`（`:697`）：**去重判断通过之后**调用 `storeAlarm(alarm)`，保证同一 `alarmId` 同一状态不重复写库。产生和清除各一行，`state` 存 0/1；
3. 命令终态：
   - `onCommandAcknowledged()`：`AckResult` 映射 0=Ok、1=Rejected、2=Failed；
   - `onCommandTimedOut()`：result=3；
   - `onCommandFailed()`：result=4（未发出），`requestId` 可能为 0 也记录；
   - `latency_ms` 未知时存 `NULL` 而不是 -1；
   - 只在终态写一次，避免同一 `requestId` 多行。

**存储侧**

- `storeAlarm` / `storeCommand` 在 worker 线程直接预编译 `INSERT` 执行，不经过批量 buffer；
- 报警、命令不参与丢弃：队列满策略只作用于遥测队列；
- 失败回滚/报错走 `storageError`，UI 状态栏提示，不静默吞掉。

**测试**

- 构造 Raised + Cleared 两条报警 → `alarms` 两行，字段（alarm_id/code/severity/state/message/ts）正确；
- 三条命令记录（成功、超时、失败）→ 三行，result/latency/message 正确；
- 关闭重开 → 数据仍在。

**完成标准**：模拟器触发过温再恢复，库中 `alarms` 恰好两条；手动发三次命令后 `commands` 行数与终态数一致。

---

## 建议提交顺序

| 提交 | 内容 | 验证 |
|---|---|---|
| 1 | 10.1 骨架 + 建表 + 迁移 + 测试 | `ctest -R storage` |
| 2 | 10.2 双队列 + 批量 + 退出 + 测试 | `ctest` + 模拟器跑 1 分钟查行数 |
| 3 | 10.3 报警/命令接线 + 测试 | 模拟器过温 + 命令，`sqlite3` 查表 |

构建/验收命令沿用项目现有方式：

```bash
cmake --build --preset linux-debug
ctest --preset linux-debug --output-on-failure

./build/linux-debug/bin/devicescope-simulator --port 9000 --rate 100 &
./build/linux-debug/bin/devicescope-client --db /tmp/ds10.db

sqlite3 /tmp/ds10.db "select count(*) from telemetry;"
sqlite3 /tmp/ds10.db "select * from alarms order by id desc limit 5;"
sqlite3 /tmp/ds10.db "select * from commands order by id desc limit 5;"
```

## 容易踩的坑

- `QSqlDatabase` 只加为 worker 线程内的局部/成员并在该线程 open/close；不要跨线程传 `QSqlDatabase` 对象。
- `removeDatabase` 前所有 `QSqlQuery` 必须已析构，否则 Qt 报 “connection still in use”。
- 确认系统装了 SQLite 驱动（`libqt6sql6-sqlite`），`isDriverAvailable` 失败要给出明确日志而不是静默不写。
- 不要在 `resetSession()` 清存储队列。
- 时间戳统一用协议里的 UTC 毫秒，不要用本地时间。
- 批量 flush、退出刷盘都在存储线程，UI 线程只发信号。
- `.gitignore` 目前忽略 `*.db`，手工测试时确认 `*.db-wal`、`*.db-shm` 也不会被提交。