#include <QtTest>

#include "core/TelemetryQueue.h"
#include "storage/StorageClient.h"

#include "devicescope/protocol/Message.h"

#include <QtCore/QAtomicInt>
#include <QtCore/QDateTime>
#include <QtCore/QFileInfo>
#include <QtCore/QTemporaryDir>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlQuery>

using devicescope::client::CommandResultCode;
using devicescope::client::StorageClient;
using devicescope::client::TelemetryQueue;
using devicescope::protocol::Alarm;
using devicescope::protocol::AlarmSeverity;
using devicescope::protocol::AlarmState;
using devicescope::protocol::CommandId;
using devicescope::protocol::DeviceState;
using devicescope::protocol::Telemetry;

namespace {

QAtomicInt connectionCounter{0};

struct SchemaSnapshot {
    QStringList tables;
    QStringList indexes;
    int version = -1;
    int versionRows = 0;
};

SchemaSnapshot readSchema(const QString &dbPath)
{
    SchemaSnapshot snapshot;
    const QString connectionName = QStringLiteral("test_storage_verify_%1")
                                       .arg(connectionCounter.fetchAndAddOrdered(1));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(dbPath);
        if (!db.open()) {
            return snapshot;
        }

        QSqlQuery query(db);
        if (query.exec(QStringLiteral(
                "SELECT name, type FROM sqlite_master WHERE type IN ('table','index')"))) {
            while (query.next()) {
                const QString name = query.value(0).toString();
                if (query.value(1).toString() == QStringLiteral("table")) {
                    // AUTOINCREMENT 会自动创建 sqlite_sequence，不属于业务表。
                    if (!name.startsWith(QStringLiteral("sqlite_"))) {
                        snapshot.tables.append(name);
                    }
                } else if (name.startsWith(QStringLiteral("idx_"))) {
                    snapshot.indexes.append(name);
                }
            }
        }

        if (query.exec(QStringLiteral("SELECT version FROM schema_version LIMIT 1"))
            && query.next()) {
            snapshot.version = query.value(0).toInt();
        }
        if (query.exec(QStringLiteral("SELECT COUNT(*) FROM schema_version")) && query.next()) {
            snapshot.versionRows = query.value(0).toInt();
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(connectionName);
    return snapshot;
}

Telemetry makeSample(quint64 timestampMs)
{
    Telemetry sample;
    sample.timestampMs = timestampMs;
    sample.temperatureC = 20.0f + static_cast<float>(timestampMs % 10);
    sample.pressureKPa = 101.0f;
    sample.rpm = 1200.0f;
    sample.deviceState = DeviceState::Running;
    return sample;
}

struct TelemetryStats {
    int rows = -1;
    qint64 minTs = 0;
    qint64 maxTs = 0;
};

TelemetryStats readTelemetry(const QString &dbPath)
{
    TelemetryStats stats;
    const QString connectionName = QStringLiteral("test_storage_telemetry_%1")
                                       .arg(connectionCounter.fetchAndAddOrdered(1));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(dbPath);
        if (!db.open()) {
            return stats;
        }
        QSqlQuery query(db);
        if (query.exec(QStringLiteral(
                "SELECT COUNT(*), COALESCE(MIN(ts), 0), COALESCE(MAX(ts), 0) FROM telemetry"))
            && query.next()) {
            stats.rows = query.value(0).toInt();
            stats.minTs = query.value(1).toLongLong();
            stats.maxTs = query.value(2).toLongLong();
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(connectionName);
    return stats;
}

struct AlarmRow {
    int deviceId = -1;
    quint32 alarmId = 0;
    qint64 ts = 0;
    int code = -1;
    int severity = -1;
    int state = -1;
    QString message;
};

QVector<AlarmRow> readAlarms(const QString &dbPath)
{
    QVector<AlarmRow> rows;
    const QString connectionName = QStringLiteral("test_storage_alarms_%1")
                                       .arg(connectionCounter.fetchAndAddOrdered(1));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(dbPath);
        if (!db.open()) {
            return rows;
        }
        QSqlQuery query(db);
        if (query.exec(QStringLiteral(
                "SELECT device_id, alarm_id, ts, code, severity, state, message"
                " FROM alarms ORDER BY id"))) {
            while (query.next()) {
                AlarmRow row;
                row.deviceId = query.value(0).toInt();
                row.alarmId = query.value(1).toUInt();
                row.ts = query.value(2).toLongLong();
                row.code = query.value(3).toInt();
                row.severity = query.value(4).toInt();
                row.state = query.value(5).toInt();
                row.message = query.value(6).toString();
                rows.append(row);
            }
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(connectionName);
    return rows;
}

struct CommandRow {
    int deviceId = -1;
    qint64 ts = 0;
    quint32 requestId = 0;
    QVariant commandType;
    int result = -1;
    QVariant latencyMs;
    QString message;
};

QVector<CommandRow> readCommands(const QString &dbPath)
{
    QVector<CommandRow> rows;
    const QString connectionName = QStringLiteral("test_storage_commands_%1")
                                       .arg(connectionCounter.fetchAndAddOrdered(1));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(dbPath);
        if (!db.open()) {
            return rows;
        }
        QSqlQuery query(db);
        if (query.exec(QStringLiteral(
                "SELECT device_id, ts, request_id, command_type, result, latency_ms, message"
                " FROM commands ORDER BY id"))) {
            while (query.next()) {
                CommandRow row;
                row.deviceId = query.value(0).toInt();
                row.ts = query.value(1).toLongLong();
                row.requestId = query.value(2).toUInt();
                row.commandType = query.value(3);
                row.result = query.value(4).toInt();
                row.latencyMs = query.value(5);
                row.message = query.value(6).toString();
                rows.append(row);
            }
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(connectionName);
    return rows;
}

} // namespace

// 存储骨架：建表、建索引、版本号与重复启动。
class StorageTest final : public QObject
{
    Q_OBJECT

private slots:
    void createsSchema();
    void reopenKeepsSchemaVersion();
    void writesBatchedTelemetry();
    void dropsOldestWhenQueueFull();
    void shutdownFlushesPendingTelemetry();
    void storesAlarms();
    void storesCommands();
    void deletesExpiredTelemetryOnStart();
};

void StorageTest::createsSchema()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    StorageClient client(dbPath);
    QSignalSpy ready(&client, &StorageClient::storageReady);
    QSignalSpy errors(&client, &StorageClient::storageError);
    QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
    QCOMPARE(errors.count(), 0);
    QCOMPARE(ready.count(), 1);
    QCOMPARE(ready.first().at(0).toString(), dbPath);
    QVERIFY(QFileInfo::exists(dbPath));

    // 关闭写连接后再从独立连接验证表结构。
    client.shutdown();

    const SchemaSnapshot snapshot = readSchema(dbPath);
    QStringList tables = snapshot.tables;
    tables.sort();
    QStringList expectedTables = {
        QStringLiteral("alarms"),
        QStringLiteral("commands"),
        QStringLiteral("schema_version"),
        QStringLiteral("telemetry"),
    };
    expectedTables.sort();
    QCOMPARE(tables, expectedTables);

    QVERIFY(snapshot.indexes.contains(QStringLiteral("idx_alarms_device_ts")));
    QVERIFY(snapshot.indexes.contains(QStringLiteral("idx_commands_device_ts")));
    QVERIFY(snapshot.indexes.contains(QStringLiteral("idx_telemetry_device_ts")));
    QCOMPARE(snapshot.version, 1);
    QCOMPARE(snapshot.versionRows, 1);
}

void StorageTest::reopenKeepsSchemaVersion()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    {
        StorageClient first(dbPath);
        QSignalSpy ready(&first, &StorageClient::storageReady);
        QSignalSpy errors(&first, &StorageClient::storageError);
        QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
        QCOMPARE(errors.count(), 0);
        QCOMPARE(ready.count(), 1);
    }

    {
        StorageClient second(dbPath);
        QSignalSpy ready(&second, &StorageClient::storageReady);
        QSignalSpy errors(&second, &StorageClient::storageError);
        QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
        QCOMPARE(errors.count(), 0);
        QCOMPARE(ready.count(), 1);
    }

    const SchemaSnapshot snapshot = readSchema(dbPath);
    QVERIFY(snapshot.tables.contains(QStringLiteral("telemetry")));
    QCOMPARE(snapshot.version, 1);
    QCOMPARE(snapshot.versionRows, 1); // 重复启动不应重复写入版本行
}

void StorageTest::writesBatchedTelemetry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    TelemetryQueue queue(8192);
    StorageClient client(dbPath, &queue);
    QSignalSpy ready(&client, &StorageClient::storageReady);
    QSignalSpy errors(&client, &StorageClient::storageError);
    QSignalSpy stats(&client, &StorageClient::statsChanged);
    QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
    QCOMPARE(errors.count(), 0);

    for (quint64 i = 0; i < 1200; ++i) {
        queue.push(makeSample(i));
    }

    // 写入统计达到 1200 说明批量提交已经完成。
    QTRY_VERIFY_WITH_TIMEOUT(
        !stats.isEmpty() && stats.last().at(0).toULongLong() >= 1200, 5000);
    QCOMPARE(stats.last().at(1).toULongLong(), quint64(0));

    client.shutdown();

    const TelemetryStats written = readTelemetry(dbPath);
    QCOMPARE(written.rows, 1200);
    QCOMPARE(written.minTs, qint64(0));
    QCOMPARE(written.maxTs, qint64(1199));
}

void StorageTest::dropsOldestWhenQueueFull()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    // 容量 10，先塞 20 条：前 10 条被丢弃，队列保留时间戳 10..19。
    TelemetryQueue queue(10);
    for (quint64 i = 0; i < 20; ++i) {
        queue.push(makeSample(i));
    }
    QCOMPARE(queue.size(), 10);
    QCOMPARE(queue.droppedCount(), quint64(10));

    StorageClient client(dbPath, &queue);
    QSignalSpy ready(&client, &StorageClient::storageReady);
    QSignalSpy errors(&client, &StorageClient::storageError);
    QSignalSpy stats(&client, &StorageClient::statsChanged);
    QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
    QCOMPARE(errors.count(), 0);

    QTRY_VERIFY_WITH_TIMEOUT(
        !stats.isEmpty() && stats.last().at(0).toULongLong() >= 10, 5000);
    QCOMPARE(stats.last().at(1).toULongLong(), quint64(10)); // 丢弃计数透传给 UI

    client.shutdown();

    const TelemetryStats written = readTelemetry(dbPath);
    QCOMPARE(written.rows, 10);
    QCOMPARE(written.minTs, qint64(10));
    QCOMPARE(written.maxTs, qint64(19));
}

void StorageTest::shutdownFlushesPendingTelemetry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    TelemetryQueue queue(8192);
    StorageClient client(dbPath, &queue);
    QSignalSpy ready(&client, &StorageClient::storageReady);
    QSignalSpy errors(&client, &StorageClient::storageError);
    QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
    QCOMPARE(errors.count(), 0);

    // 300 行不足一个批次，正常不会立即提交；退出时必须刷盘。
    for (quint64 i = 0; i < 300; ++i) {
        queue.push(makeSample(i));
    }
    client.shutdown();

    const TelemetryStats written = readTelemetry(dbPath);
    QCOMPARE(written.rows, 300);
}

void StorageTest::storesAlarms()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    StorageClient client(dbPath);
    QSignalSpy ready(&client, &StorageClient::storageReady);
    QSignalSpy errors(&client, &StorageClient::storageError);
    QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
    QCOMPARE(errors.count(), 0);
    client.setDeviceId(42);

    Alarm raised;
    raised.alarmId = 7;
    raised.code = 1001;
    raised.severity = AlarmSeverity::Warning;
    raised.timestampMs = 123456;
    raised.state = AlarmState::Raised;
    raised.message = QStringLiteral("温度过高");
    client.storeAlarm(raised);

    Alarm cleared = raised;
    cleared.timestampMs = 124000;
    cleared.state = AlarmState::Cleared;
    cleared.message = QStringLiteral("恢复正常");
    client.storeAlarm(cleared);
    client.shutdown();

    const QVector<AlarmRow> rows = readAlarms(dbPath);
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.at(0).deviceId, 42);
    QCOMPARE(rows.at(0).alarmId, quint32(7));
    QCOMPARE(rows.at(0).ts, qint64(123456));
    QCOMPARE(rows.at(0).code, 1001);
    QCOMPARE(rows.at(0).severity, static_cast<int>(AlarmSeverity::Warning));
    QCOMPARE(rows.at(0).state, static_cast<int>(AlarmState::Raised));
    QCOMPARE(rows.at(0).message, QStringLiteral("温度过高"));
    QCOMPARE(rows.at(1).state, static_cast<int>(AlarmState::Cleared));
    QCOMPARE(rows.at(1).message, QStringLiteral("恢复正常"));
}

void StorageTest::storesCommands()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    StorageClient client(dbPath);
    QSignalSpy ready(&client, &StorageClient::storageReady);
    QSignalSpy errors(&client, &StorageClient::storageError);
    QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
    QCOMPARE(errors.count(), 0);
    client.setDeviceId(9);

    client.storeCommand(11, static_cast<int>(CommandId::Start), CommandResultCode::Ok, 15,
                        QStringLiteral("ok"));
    client.storeCommand(12, static_cast<int>(CommandId::Stop), CommandResultCode::Timeout, -1,
                        QStringLiteral("timeout"));
    client.storeCommand(13, -1, CommandResultCode::NotSent, -1, QStringLiteral("未连接"));
    client.shutdown();

    const QVector<CommandRow> rows = readCommands(dbPath);
    QCOMPARE(rows.size(), 3);

    QCOMPARE(rows.at(0).deviceId, 9);
    QVERIFY(rows.at(0).ts > 0);
    QCOMPARE(rows.at(0).requestId, quint32(11));
    QCOMPARE(rows.at(0).commandType.toInt(), static_cast<int>(CommandId::Start));
    QCOMPARE(rows.at(0).result, static_cast<int>(CommandResultCode::Ok));
    QCOMPARE(rows.at(0).latencyMs.toLongLong(), qint64(15));
    QCOMPARE(rows.at(0).message, QStringLiteral("ok"));

    QCOMPARE(rows.at(1).result, static_cast<int>(CommandResultCode::Timeout));
    QVERIFY(rows.at(1).latencyMs.isNull()); // 未知延迟写 NULL

    QVERIFY(rows.at(2).commandType.isNull()); // 未发出的命令没有类型
    QCOMPARE(rows.at(2).result, static_cast<int>(CommandResultCode::NotSent));
    QCOMPARE(rows.at(2).message, QStringLiteral("未连接"));
}

void StorageTest::deletesExpiredTelemetryOnStart()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = dir.filePath(QStringLiteral("devicescope.db"));

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 expiredTs = now - 8LL * 24 * 60 * 60 * 1000;
    const qint64 freshTs = now - 24LL * 60 * 60 * 1000;

    {
        TelemetryQueue queue(16);
        StorageClient client(dbPath, &queue);
        QSignalSpy ready(&client, &StorageClient::storageReady);
        QSignalSpy errors(&client, &StorageClient::storageError);
        QSignalSpy stats(&client, &StorageClient::statsChanged);
        QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
        QCOMPARE(errors.count(), 0);

        queue.push(makeSample(static_cast<quint64>(expiredTs)));
        queue.push(makeSample(static_cast<quint64>(freshTs)));
        QTRY_VERIFY_WITH_TIMEOUT(
            !stats.isEmpty() && stats.last().at(0).toULongLong() >= 2, 5000);
    }

    // 第二个实例启动时执行保留清理，过期行应被删除。
    {
        StorageClient client(dbPath);
        QSignalSpy ready(&client, &StorageClient::storageReady);
        QSignalSpy errors(&client, &StorageClient::storageError);
        QTRY_VERIFY_WITH_TIMEOUT(ready.count() + errors.count() > 0, 5000);
        QCOMPARE(errors.count(), 0);
        QCOMPARE(ready.count(), 1);
    }

    const TelemetryStats stats = readTelemetry(dbPath);
    QCOMPARE(stats.rows, 1);
    QCOMPARE(stats.minTs, freshTs);
    QCOMPARE(stats.maxTs, freshTs);
}

QTEST_GUILESS_MAIN(StorageTest)

#include "test_storage.moc"