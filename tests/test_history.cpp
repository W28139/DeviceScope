#include <QtTest>

#include "core/TelemetryQueue.h"
#include "storage/HistoryRepository.h"
#include "storage/StorageClient.h"

#include "devicescope/protocol/Message.h"

#include <QtCore/QDateTime>
#include <QtCore/QTemporaryDir>

using devicescope::client::HistoryPage;
using devicescope::client::HistoryQuery;
using devicescope::client::HistoryRepository;
using devicescope::client::StorageClient;
using devicescope::client::TelemetryQueue;
using devicescope::protocol::DeviceState;
using devicescope::protocol::Telemetry;

namespace {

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

void pushRange(TelemetryQueue &queue, quint64 base, int count)
{
    for (int i = 0; i < count; ++i) {
        queue.push(makeSample(base + static_cast<quint64>(i)));
    }
}

} // namespace

// 历史查询：分页顺序、时间范围、单页上限与 CSV 输出。
class HistoryTest final : public QObject
{
    Q_OBJECT

private slots:
    void queriesPageNewestFirst();
    void timeRangeIsInclusive();
    void clampsLimitTo1000();
    void exportsCurrentPageCsv();
};

void HistoryTest::queriesPageNewestFirst()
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

    const quint64 base = 1'000'000;
    pushRange(queue, base, 250);
    QTRY_VERIFY_WITH_TIMEOUT(
        !stats.isEmpty() && stats.last().at(0).toULongLong() >= 250, 5000);

    HistoryRepository repo(dbPath);
    QString error;
    QVERIFY2(repo.open(&error), qPrintable(error));

    HistoryQuery request;
    request.fromMs = static_cast<qint64>(base);
    request.toMs = static_cast<qint64>(base + 249);
    request.limit = 100;

    const HistoryPage first = repo.query(request);
    QVERIFY2(first.ok(), qPrintable(first.error));
    QCOMPARE(first.rows.size(), qsizetype(100));
    QCOMPARE(first.rows.first().timestampMs, base + 249);
    QCOMPARE(first.rows.last().timestampMs, base + 150);
    QVERIFY(first.hasMore);

    request.offset = 100;
    const HistoryPage second = repo.query(request);
    QVERIFY2(second.ok(), qPrintable(second.error));
    QCOMPARE(second.rows.size(), qsizetype(100));
    QCOMPARE(second.rows.first().timestampMs, base + 149);
    QCOMPARE(second.rows.last().timestampMs, base + 50);
    QVERIFY(second.hasMore);

    request.offset = 200;
    const HistoryPage last = repo.query(request);
    QVERIFY2(last.ok(), qPrintable(last.error));
    QCOMPARE(last.rows.size(), qsizetype(50));
    QCOMPARE(last.rows.first().timestampMs, base + 49);
    QCOMPARE(last.rows.last().timestampMs, base);
    QVERIFY(!last.hasMore);

    request.offset = 300;
    const HistoryPage beyond = repo.query(request);
    QVERIFY2(beyond.ok(), qPrintable(beyond.error));
    QCOMPARE(beyond.rows.size(), qsizetype(0));
    QVERIFY(!beyond.hasMore);

    repo.close();
    client.shutdown();
}

void HistoryTest::timeRangeIsInclusive()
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

    const quint64 base = 2'000'000;
    pushRange(queue, base, 50);
    QTRY_VERIFY_WITH_TIMEOUT(
        !stats.isEmpty() && stats.last().at(0).toULongLong() >= 50, 5000);

    HistoryRepository repo(dbPath);
    QString error;
    QVERIFY2(repo.open(&error), qPrintable(error));

    HistoryQuery request;
    request.fromMs = static_cast<qint64>(base + 10);
    request.toMs = static_cast<qint64>(base + 20);
    request.limit = 100;

    const HistoryPage page = repo.query(request);
    QVERIFY2(page.ok(), qPrintable(page.error));
    QCOMPARE(page.rows.size(), qsizetype(11));
    QCOMPARE(page.rows.first().timestampMs, base + 20);
    QCOMPARE(page.rows.last().timestampMs, base + 10);
    QVERIFY(!page.hasMore);

    repo.close();
    client.shutdown();
}

void HistoryTest::clampsLimitTo1000()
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

    const quint64 base = 3'000'000;
    pushRange(queue, base, 1100);
    QTRY_VERIFY_WITH_TIMEOUT(
        !stats.isEmpty() && stats.last().at(0).toULongLong() >= 1100, 5000);

    HistoryRepository repo(dbPath);
    QString error;
    QVERIFY2(repo.open(&error), qPrintable(error));

    HistoryQuery request;
    request.fromMs = static_cast<qint64>(base);
    request.toMs = static_cast<qint64>(base + 1099);
    request.limit = 5000; // 超过上限，应被钳制为 1000

    const HistoryPage page = repo.query(request);
    QVERIFY2(page.ok(), qPrintable(page.error));
    QCOMPARE(page.rows.size(), qsizetype(1000));
    QCOMPARE(page.rows.first().timestampMs, base + 1099);
    QCOMPARE(page.rows.last().timestampMs, base + 100);
    QVERIFY(page.hasMore);

    repo.close();
    client.shutdown();
}

void HistoryTest::exportsCurrentPageCsv()
{
    const quint64 timestampMs = 1'700'000'000'000ULL;
    Telemetry sample = makeSample(timestampMs);
    sample.temperatureC = 25.5f;
    sample.deviceState = DeviceState::Fault;

    const QByteArray csv = HistoryRepository::toCsv({sample});
    QVERIFY(csv.startsWith(QByteArray("\xEF\xBB\xBF")));
    QCOMPARE(csv.count('\n'), qsizetype(2)); // 表头 + 1 行数据
    QVERIFY(csv.contains(QStringLiteral("时间,温度 (°C),压力 (kPa),转速 (rpm),状态").toUtf8()));
    QVERIFY(csv.contains(QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(timestampMs))
                             .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
                             .toUtf8()));
    QVERIFY(csv.contains("25.5"));
    QVERIFY(csv.contains(QStringLiteral("故障").toUtf8()));
}

QTEST_GUILESS_MAIN(HistoryTest)
#include "test_history.moc"
