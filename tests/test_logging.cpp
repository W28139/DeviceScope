#include <QtTest>

#include "core/Logging.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QLoggingCategory>
#include <QtCore/QTemporaryDir>

#include <thread>
#include <vector>

using devicescope::client::LogEntry;
using devicescope::client::LogHub;
using devicescope::client::RotatingFileSink;
using devicescope::client::applyLogLevel;
using devicescope::client::installLogging;
using devicescope::client::lcDb;
using devicescope::client::lcNet;
using devicescope::client::uninstallLogging;

namespace {

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

} // namespace

class LoggingTest final : public QObject
{
    Q_OBJECT

private slots:
    void rotationKeepsTwoFiles();
    void defaultThresholdRotatesAtFiveMegabytes();
    void handlerWritesCategorizedLine();
    void debugFilteredByLevel();
    void hubReceivesCategorizedEntry();
    void concurrentMessagesAreNotLost();

    void cleanup();
};

void LoggingTest::cleanup()
{
    // 每个用例结束都恢复默认 handler，避免影响下一个用例和 Qt Test 自身输出。
    uninstallLogging();
    QLoggingCategory::setFilterRules(QString());
}

void LoggingTest::rotationKeepsTwoFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath(QStringLiteral("app.log"));
    RotatingFileSink sink(path, 100);
    QString error;
    QVERIFY2(sink.open(&error), qPrintable(error));

    // 每行 31 字节（含换行），写 10 行会触发多次滚动。
    const QByteArray line = QByteArrayLiteral("012345678901234567890123456789");
    for (int i = 0; i < 10; ++i) {
        QVERIFY(sink.writeLine(line));
    }
    sink.close();

    QVERIFY(QFile::exists(path));
    QVERIFY(QFile::exists(path + QStringLiteral(".1")));
    QVERIFY(!QFile::exists(path + QStringLiteral(".2")));
    QVERIFY(!readFile(path).isEmpty());
    QVERIFY(!readFile(path + QStringLiteral(".1")).isEmpty());
}

void LoggingTest::defaultThresholdRotatesAtFiveMegabytes()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath(QStringLiteral("app.log"));
    RotatingFileSink sink(path); // 默认阈值 5 MB
    QString error;
    QVERIFY2(sink.open(&error), qPrintable(error));

    const QByteArray line(1024, 'x');
    const qint64 perLine = line.size() + 1;
    const int lines = static_cast<int>(
        RotatingFileSink::kDefaultMaxBytes / perLine) + 10;
    for (int i = 0; i < lines; ++i) {
        QVERIFY(sink.writeLine(line));
    }
    sink.close();

    QVERIFY(QFile::exists(path + QStringLiteral(".1")));
    // 新文件只保留滚动后的少量行，不会在 5 MB 之外继续增长。
    QVERIFY(QFileInfo(path).size()
            < RotatingFileSink::kDefaultMaxBytes + perLine);
}

void LoggingTest::handlerWritesCategorizedLine()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath(QStringLiteral("logs/app.log"));
    installLogging(path, 1024 * 1024);
    QVERIFY(applyLogLevel(QStringLiteral("info")));

    qCInfo(lcDb) << "hello-db";
    uninstallLogging();

    const QByteArray content = readFile(path);
    QVERIFY(content.contains("app.db"));
    QVERIFY(content.contains("hello-db"));
    QVERIFY(content.contains("[INFO"));
}

void LoggingTest::debugFilteredByLevel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath(QStringLiteral("app.log"));
    installLogging(path, 1024 * 1024);

    QVERIFY(applyLogLevel(QStringLiteral("info")));
    qCDebug(lcNet) << "hidden-debug-marker";
    QVERIFY(applyLogLevel(QStringLiteral("debug")));
    qCDebug(lcNet) << "visible-debug-marker";
    uninstallLogging();

    const QByteArray content = readFile(path);
    QVERIFY(!content.contains("hidden-debug-marker"));
    QVERIFY(content.contains("visible-debug-marker"));
}

void LoggingTest::hubReceivesCategorizedEntry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    installLogging(dir.filePath(QStringLiteral("app.log")));
    QVERIFY(applyLogLevel(QStringLiteral("info")));

    // handler 在任意线程调用，这里验证它能排队投递回 UI 线程。
    LogEntry received;
    QObject::connect(LogHub::instance(), &LogHub::entryAdded, this,
                     [&received](const LogEntry &entry) { received = entry; });

    qCInfo(lcDb) << "hub-marker";
    QTRY_COMPARE_WITH_TIMEOUT(received.message, QStringLiteral("hub-marker"), 2000);
    QCOMPARE(received.category, QStringLiteral("app.db"));
    QCOMPARE(static_cast<int>(received.level),
             static_cast<int>(devicescope::client::LogLevel::Info));
}

void LoggingTest::concurrentMessagesAreNotLost()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    installLogging(dir.filePath(QStringLiteral("app.log")), 10 * 1024 * 1024);
    QVERIFY(applyLogLevel(QStringLiteral("info")));

    constexpr int kThreads = 4;
    constexpr int kPerThread = 50;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([t] {
            for (int i = 0; i < kPerThread; ++i) {
                qCInfo(lcNet) << QStringLiteral("thread-%1-%2").arg(t).arg(i);
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }
    uninstallLogging();

    const QString path = dir.filePath(QStringLiteral("app.log"));
    const QByteArray content = readFile(path);
    for (int t = 0; t < kThreads; ++t) {
        for (int i = 0; i < kPerThread; ++i) {
            const QByteArray marker =
                QStringLiteral("thread-%1-%2").arg(t).arg(i).toUtf8();
            QVERIFY2(content.contains(marker), marker.constData());
        }
    }
}

QTEST_GUILESS_MAIN(LoggingTest)

#include "test_logging.moc"