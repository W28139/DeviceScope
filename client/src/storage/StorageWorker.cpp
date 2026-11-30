#include "storage/StorageWorker.h"

#include "core/Logging.h"
#include "core/TelemetryQueue.h"

#include <QtCore/QAtomicInt>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtSql/QSqlError>
#include <QtSql/QSqlQuery>

namespace devicescope::client {

namespace {

constexpr int kSchemaVersion = 1;
constexpr int kDrainIntervalMs = 100;  // 从队列取数据的频率
constexpr int kMaxDrainPerTick = 2000; // 单次最多取出的样本数
constexpr int kBatchRows = 500;        // 达到该行数立即提交
constexpr qint64 kBatchIntervalMs = 1000; // 或最多积压 1 秒
constexpr qint64 kRetentionMs = 7LL * 24 * 60 * 60 * 1000; // 历史数据保留 7 天

// 每个 StorageWorker 使用唯一连接名，避免测试中多个实例互相干扰。
QAtomicInt connectionCounter{0};

const char *const kPragmas[] = {
    "PRAGMA journal_mode=WAL",
    "PRAGMA synchronous=NORMAL",
    "PRAGMA busy_timeout=3000",
};

const char *const kSchemaStatements[] = {
    "CREATE TABLE IF NOT EXISTS schema_version (version INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS telemetry ("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " device_id INTEGER NOT NULL,"
    " ts INTEGER NOT NULL,"
    " temperature REAL,"
    " pressure REAL,"
    " rpm REAL,"
    " state INTEGER)",
    "CREATE INDEX IF NOT EXISTS idx_telemetry_device_ts ON telemetry(device_id, ts)",
    "CREATE TABLE IF NOT EXISTS alarms ("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " device_id INTEGER NOT NULL,"
    " alarm_id INTEGER NOT NULL,"
    " ts INTEGER NOT NULL,"
    " code INTEGER,"
    " severity INTEGER,"
    " state INTEGER,"
    " message TEXT)",
    "CREATE INDEX IF NOT EXISTS idx_alarms_device_ts ON alarms(device_id, ts)",
    "CREATE TABLE IF NOT EXISTS commands ("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " device_id INTEGER NOT NULL,"
    " ts INTEGER NOT NULL,"
    " request_id INTEGER NOT NULL,"
    " command_type INTEGER,"
    " result INTEGER,"
    " latency_ms INTEGER,"
    " message TEXT)",
    "CREATE INDEX IF NOT EXISTS idx_commands_device_ts ON commands(device_id, ts)",
};

} // namespace

// 存储线程启动入口：打开数据库 -> 执行迁移 -> 启动批量写入 -> 通知就绪
void StorageWorker::start(const QString &dbPath, TelemetryQueue *telemetryQueue)
{
    m_telemetry = telemetryQueue;

    if (!openDatabase(dbPath)) {
        return;                    // 打开失败，openDatabase 内部已发错误信号
    }
    if (!migrate()) {
        closeDatabase();           // 迁移失败就不要留半开的连接
        return;
    }

    // 清理失败不阻塞启动：只是旧数据多留一会儿，不应影响写入和查询。
    applyRetention();

    // 定时器必须在存储线程中创建，回调和 QSqlDatabase 操作都留在本线程。
    m_flushTimer = new QTimer(this);
    m_flushTimer->setInterval(kDrainIntervalMs);
    connect(m_flushTimer, &QTimer::timeout, this, &StorageWorker::onTick);
    m_flushTimer->start();

    emit storageReady(dbPath);     // 一切就绪，通知外部可以开始写入/查询
}

void StorageWorker::setDeviceId(quint16 deviceId)
{
    m_deviceId = deviceId;
}

// 报警量少且要求不丢弃，直接单条写入；时间戳使用协议里的 UTC 毫秒。
void StorageWorker::storeAlarm(const devicescope::protocol::Alarm &alarm)
{
    if (!m_db.isOpen()) {
        reportError(tr("数据库未打开，无法写入报警"));
        return;
    }

    QSqlQuery query(m_db);
    query.prepare(QStringLiteral(
        "INSERT INTO alarms(device_id, alarm_id, ts, code, severity, state, message)"
        " VALUES(?, ?, ?, ?, ?, ?, ?)"));
    query.addBindValue(m_deviceId);
    query.addBindValue(alarm.alarmId);
    query.addBindValue(static_cast<qint64>(alarm.timestampMs));
    query.addBindValue(alarm.code);
    query.addBindValue(static_cast<int>(alarm.severity));
    query.addBindValue(static_cast<int>(alarm.state));
    query.addBindValue(alarm.message);
    if (!query.exec()) {
        reportError(tr("写入报警失败: %1").arg(query.lastError().text()));
    }
}

// 命令只在终态写一次；类型或延迟未知时写 NULL。
void StorageWorker::storeCommand(quint32 requestId, int commandType, int result,
                                 qint64 latencyMs, const QString &message)
{
    if (!m_db.isOpen()) {
        reportError(tr("数据库未打开，无法写入命令"));
        return;
    }

    QSqlQuery query(m_db);
    query.prepare(QStringLiteral(
        "INSERT INTO commands(device_id, ts, request_id, command_type, result,"
        " latency_ms, message) VALUES(?, ?, ?, ?, ?, ?, ?)"));
    query.addBindValue(m_deviceId);
    query.addBindValue(QDateTime::currentMSecsSinceEpoch());
    query.addBindValue(requestId);
    query.addBindValue(commandType >= 0 ? QVariant(commandType) : QVariant());
    query.addBindValue(result);
    query.addBindValue(latencyMs >= 0 ? QVariant(latencyMs) : QVariant());
    query.addBindValue(message);
    if (!query.exec()) {
        reportError(tr("写入命令失败: %1").arg(query.lastError().text()));
    }
}

// 写日志与发信号保持同一条消息，避免两处文本不一致。
void StorageWorker::reportError(const QString &message)
{
    qCWarning(lcDb) << message;
    emit storageError(message);
}

// 定时取数：达到 500 行或已积压 1 秒就提交一个事务。
void StorageWorker::onTick()
{
    // 从TelemetryQueue中取出数据
    drainQueue(kMaxDrainPerTick);

    const bool batchFull = m_buffer.size() >= kBatchRows;
    const bool batchExpired =
        !m_buffer.isEmpty() && m_batchClock.isValid()
        && m_batchClock.elapsed() >= kBatchIntervalMs;
    if (batchFull || batchExpired) {
        flushBuffer();
    }
}

void StorageWorker::drainQueue(int maxSamples)
{
    if (m_telemetry == nullptr) {
        return;
    }

    const auto samples = m_telemetry->drain(maxSamples);
    if (samples.isEmpty()) {
        return;
    }
    if (m_buffer.isEmpty()) {
        m_batchClock.start(); // 1 秒窗口从缓冲区第一条样本开始计算
    }
    m_buffer.append(samples);
}

// 单事务写入整个缓冲区；失败时回滚并清空，避免坏数据无限重试。
bool StorageWorker::flushBuffer()
{
    if (m_buffer.isEmpty()) {
        return true;
    }
    if (!m_db.isOpen()) {
        reportError(tr("数据库未打开，无法写入遥测"));
        m_buffer.clear();
        return false;
    }

    if (!m_db.transaction()) {
        reportError(tr("开启写入事务失败: %1").arg(m_db.lastError().text()));
        m_buffer.clear();
        return false;
    }

    bool ok = true;
    {
        QSqlQuery query(m_db);
        query.prepare(QStringLiteral(
            "INSERT INTO telemetry(device_id, ts, temperature, pressure, rpm, state)"
            " VALUES(?, ?, ?, ?, ?, ?)"));
        for (const auto &sample : m_buffer) {
            query.addBindValue(m_deviceId);
            query.addBindValue(static_cast<qint64>(sample.timestampMs));
            query.addBindValue(sample.temperatureC);
            query.addBindValue(sample.pressureKPa);
            query.addBindValue(sample.rpm);
            query.addBindValue(static_cast<int>(sample.deviceState));
            if (!query.exec()) {
                reportError(tr("写入遥测失败: %1").arg(query.lastError().text()));
                ok = false;
                break;
            }
        }
    } // query 必须在 commit/rollback 之前析构

    if (!ok || !m_db.commit()) {
        if (ok) {
            reportError(tr("提交遥测事务失败: %1").arg(m_db.lastError().text()));
        }
        m_db.rollback();
        m_buffer.clear();
        return false;
    }

    const quint64 written = static_cast<quint64>(m_buffer.size());
    m_writtenRows += written;
    m_buffer.clear();
    emit statsChanged(m_writtenRows,
                      m_telemetry != nullptr ? m_telemetry->droppedCount() : 0);
    return true;
}

// 打开 SQLite 数据库：检查驱动 -> 建目录 -> 加连接 -> open -> 设 PRAGMA
bool StorageWorker::openDatabase(const QString &dbPath)
{
    // 1. 驱动检查：没编进 SQLite 驱动就直接失败，避免后面报奇怪的错误
    if (!QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE"))) {
        reportError(tr("SQLite 驱动不可用"));
        return false;
    }

    // 2. 确保数据库所在目录存在（AppDataLocation 首次运行时可能不存在）
    const QFileInfo info(dbPath);
    if (!QDir().mkpath(info.absolutePath())) {
        reportError(tr("无法创建数据库目录: %1").arg(info.absolutePath()));
        return false;
    }

    // 3. 生成唯一连接名（原子自增），避免同名连接冲突
    m_connectionName = QStringLiteral("devicescope_storage_%1")
                           .arg(connectionCounter.fetchAndAddOrdered(1));
    m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    m_db.setDatabaseName(dbPath);
    if (!m_db.open()) {
        reportError(tr("打开数据库失败: %1").arg(m_db.lastError().text()));
        closeDatabase();           // 已注册的连接要清掉，防止泄漏
        return false;
    }

    // 4. 设置 PRAGMA（WAL、synchronous、busy_timeout 等）
    //    QSqlQuery 必须在 closeDatabase 之前析构，所以放进独立作用域。
    QString pragmaError;
    {
        QSqlQuery query(m_db);
        for (const char *pragma : kPragmas) {
            if (!query.exec(QString::fromLatin1(pragma))) {
                pragmaError = query.lastError().text();
                break;             // 任一 PRAGMA 失败就停
            }
        }
    }
    if (!pragmaError.isEmpty()) {
        reportError(tr("设置数据库参数失败: %1").arg(pragmaError));
        closeDatabase();           // PRAGMA 失败同样要清理连接
        return false;
    }
    qCInfo(lcDb) << "database opened:" << dbPath;
    return true;
}

// 按版本号迁移
// 数据库迁移入口：读当前版本 -> 按顺序执行迁移 -> 全部成功后一次性提交
bool StorageWorker::migrate()
{
    const int version = schemaVersion();

    // 库比程序还新：可能是高版本程序写的库，拒绝打开
    if (version > kSchemaVersion) {
        reportError(tr("数据库版本 %1 高于程序支持的 %2")
                        .arg(version)
                        .arg(kSchemaVersion));
        return false;
    }
    // 已是最新版本，无需迁移
    if (version == kSchemaVersion) {
        return true;
    }

    // 所有迁移步骤放进同一个事务，任一步失败就整体回滚
    if (!m_db.transaction()) {
        reportError(tr("开启迁移事务失败: %1").arg(m_db.lastError().text()));
        return false;
    }

    bool ok = true;
    // 从当前版本逐级升到目标版本（1 -> 2 -> 3 ...），任一步失败立即停止
    for (int target = version + 1; target <= kSchemaVersion && ok; ++target) {
        switch (target) {
        case 1:
            ok = migrateToVersion1();
            break;
        default:
            // 理论上不该走到：kSchemaVersion 提高了但没写对应迁移函数
            reportError(tr("缺少到版本 %1 的迁移").arg(target));
            ok = false;
            break;
        }
    }

    // 迁移失败或提交失败，都回滚，保证库停留在迁移前的一致状态
    if (!ok || !m_db.commit()) {
        if (ok) {
            // 只有“迁移本身成功但 commit 失败”才报提交错误
            reportError(tr("提交迁移事务失败: %1").arg(m_db.lastError().text()));
        }
        m_db.rollback();
        return false;
    }
    return true;
}

// 迁移到 schema 版本 1：建表 + 写入版本号
bool StorageWorker::migrateToVersion1()
{
    // 逐条执行建表语句
    QSqlQuery query(m_db);
    for (const char *statement : kSchemaStatements) {
        if (!query.exec(QString::fromLatin1(statement))) {
            reportError(tr("建表失败: %1").arg(query.lastError().text()));
            return false;
        }
    }

    // 版本表只保留一行：先清空再写入当前版本 1
    if (!query.exec(QStringLiteral("DELETE FROM schema_version"))
        || !query.exec(QStringLiteral("INSERT INTO schema_version(version) VALUES(1)"))) {
        reportError(tr("写入数据库版本失败: %1").arg(query.lastError().text()));
        return false;
    }
    return true;
}

// 启动时删除超过保留期的遥测；报警和命令记录量小，不在这里清理。
bool StorageWorker::applyRetention()
{
    QSqlQuery query(m_db);
    if (!query.prepare(QStringLiteral("DELETE FROM telemetry WHERE ts < ?"))) {
        reportError(tr("清理过期遥测失败: %1").arg(query.lastError().text()));
        return false;
    }
    query.addBindValue(QDateTime::currentMSecsSinceEpoch() - kRetentionMs);
    if (!query.exec()) {
        reportError(tr("清理过期遥测失败: %1").arg(query.lastError().text()));
        return false;
    }
    return true;
}

int StorageWorker::schemaVersion() const
{
    QSqlQuery query(m_db);
    if (!query.exec(QStringLiteral("SELECT version FROM schema_version LIMIT 1"))
        || !query.next()) {
        return 0; // 表不存在或没有版本行
    }
    return query.value(0).toInt();
}

void StorageWorker::closeDatabase()
{
    if (m_connectionName.isEmpty()) {
        return;
    }

    if (m_db.isValid()) {
        m_db.close();
    }
    // removeDatabase 前必须销毁所有引用该连接的 QSqlDatabase 对象。
    m_db = QSqlDatabase();                        // ① 让成员变量放弃对连接的引用
    QSqlDatabase::removeDatabase(m_connectionName); // ② 从 Qt 的全局连接表里移除该连接
    m_connectionName.clear();                     // ③ 清空记录的名字，避免误用
}

void StorageWorker::flushAndClose()
{
    if (m_flushTimer != nullptr) {
        m_flushTimer->stop();      // 停止接收新的定时任务
    }

    // 退出前把队列剩余样本全部取出再提交，避免已入队数据丢失。
    if (m_telemetry != nullptr) {
        for (int round = 0; round < 1000; ++round) {
            const auto samples = m_telemetry->drain(kMaxDrainPerTick);
            if (samples.isEmpty()) {
                break;
            }
            m_buffer.append(samples);
        }
    }
    flushBuffer();

    qCInfo(lcDb) << "storage closed";
    closeDatabase();
    QThread::currentThread()->quit();
}

} // namespace devicescope::client