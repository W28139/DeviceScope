// 故障集成测试：用 QProcess 启动真实的模拟器可执行文件，通过随机端口连接，
// 验证正常链路和各类故障注入场景。无显示环境下可运行（QTEST_GUILESS_MAIN）。
#include <QtTest>

#include "network/ConnectionState.h"
#include "network/NetworkClient.h"
#include "storage/HistoryRepository.h"
#include "storage/StorageClient.h"

#include "devicescope/protocol/Message.h"

#include <QtCore/QAtomicInt>
#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QProcess>
#include <QtCore/QTemporaryDir>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlQuery>

using namespace devicescope::client;
using namespace devicescope::protocol;

namespace {

ConnectionState lastState(const QSignalSpy &spy)
{
    if (spy.isEmpty()) {
        return ConnectionState::Disconnected;
    }
    return spy.last().at(0).value<ConnectionState>();
}

template <typename Predicate>
bool waitFor(Predicate predicate, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) {
            return true;
        }
        QTest::qWait(20);
    }
    return predicate();
}

// 启动模拟器进程，从 stdout 的 LISTENING 行读取实际端口。
class SimulatorProcess final
{
public:
    ~SimulatorProcess() { stop(); }

    bool start(const QStringList &extraArgs, QString *error)
    {
        QStringList args{QStringLiteral("--port"), QStringLiteral("0"), QStringLiteral("--rate"),
                         QStringLiteral("20")};
        args.append(extraArgs);

        m_process.setProcessChannelMode(QProcess::SeparateChannels);
        m_process.start(QStringLiteral(DEVICESCOPE_SIMULATOR_PATH), args);
        if (!m_process.waitForStarted(5000)) {
            *error = QStringLiteral("模拟器启动失败: %1").arg(m_process.errorString());
            return false;
        }

        QByteArray output;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 5000) {
            if (m_process.state() == QProcess::NotRunning) {
                break;
            }
            if (m_process.waitForReadyRead(100)) {
                output += m_process.readAllStandardOutput();
                for (const QByteArray &line : output.split('\n')) {
                    const QByteArray trimmed = line.trimmed();
                    if (trimmed.startsWith("LISTENING ")) {
                        bool ok = false;
                        const uint port = trimmed.mid(10).toUInt(&ok);
                        if (ok && port > 0 && port <= 65535) {
                            m_port = static_cast<quint16>(port);
                            return true;
                        }
                    }
                }
            }
        }
        *error = QStringLiteral("模拟器未输出 LISTENING: %1")
                     .arg(QString::fromUtf8(output));
        return false;
    }

    void stop()
    {
        if (m_process.state() != QProcess::NotRunning) {
            m_process.kill();
            m_process.waitForFinished(3000);
        }
    }

    quint16 port() const { return m_port; }

private:
    QProcess m_process;
    quint16 m_port = 0;
};

QAtomicInt g_connectionCounter{0};

int countRows(const QString &dbPath, const QString &table)
{
    int count = -1;
    const QString connectionName = QStringLiteral("integration_verify_%1")
                                       .arg(g_connectionCounter.fetchAndAddOrdered(1));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(dbPath);
        if (db.open()) {
            QSqlQuery query(db);
            if (query.exec(QStringLiteral("SELECT COUNT(*) FROM %1").arg(table))
                && query.next()) {
                count = query.value(0).toInt();
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connectionName);
    return count;
}

} // namespace

class FaultIntegrationTest final : public QObject
{
    Q_OBJECT

private slots:
    void connectTelemetryAndCommand();
    void commandTimeoutWithDelayedFrames();
    void deviceDisconnectTriggersReconnect();
    void crcErrorsAreDropped();
    void splitFramesAreReassembled();
    void oversizeIsFatal();
    void alarmRaiseAndClear();
    void telemetryPersistsAndQueriesHistory();
};

void FaultIntegrationTest::connectTelemetryAndCommand()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--rate"), QStringLiteral("50")}, &error),
             qPrintable(error));

    NetworkClient client;
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);
    QSignalSpy handshakeSpy(&client, &NetworkClient::handshakeSucceeded);
    QSignalSpy ackSpy(&client, &NetworkClient::commandAcknowledged);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));
    QCOMPARE(handshakeSpy.count(), 1);

    QVERIFY(waitFor([&] { return client.telemetryQueue()->size() > 0; }, 3000));

    client.sendCommand(CommandId::Start);
    QVERIFY(waitFor([&] { return ackSpy.count() >= 1; }, 3000));
    const QList<QVariant> ack = ackSpy.first();
    QCOMPARE(ack.at(1).value<CommandId>(), CommandId::Start);
    QCOMPARE(ack.at(2).value<AckResult>(), AckResult::Ok);

    client.disconnectFromHost();
}

void FaultIntegrationTest::commandTimeoutWithDelayedFrames()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--fault"), QStringLiteral("delay=3500")},
                             &error),
             qPrintable(error));

    NetworkClient client;
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);
    QSignalSpy ackSpy(&client, &NetworkClient::commandAcknowledged);
    QSignalSpy timeoutSpy(&client, &NetworkClient::commandTimedOut);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));

    client.sendCommand(CommandId::Start);
    // 命令默认 3 秒超时，ACK 被延迟 3.5 秒，应只看到超时。
    QVERIFY(waitFor([&] { return timeoutSpy.count() == 1; }, 6000));
    QCOMPARE(ackSpy.count(), 0);

    client.disconnectFromHost();
}

void FaultIntegrationTest::deviceDisconnectTriggersReconnect()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--fault"), QStringLiteral("disconnect")}, &error),
             qPrintable(error));

    NetworkClient client;
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);
    QSignalSpy reconnectSpy(&client, &NetworkClient::reconnectScheduled);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));
    QVERIFY(waitFor([&] { return reconnectSpy.count() >= 1; }, 5000));

    client.disconnectFromHost();
}

void FaultIntegrationTest::crcErrorsAreDropped()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--fault"), QStringLiteral("crc=3")}, &error),
             qPrintable(error));

    NetworkClient client;
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);
    QSignalSpy statsSpy(&client, &NetworkClient::statsChanged);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));

    // 前 3 个业务帧被破坏，客户端丢弃坏包后应继续收到合法遥测。
    QVERIFY(waitFor([&] {
        return !statsSpy.isEmpty() && statsSpy.last().at(0).toULongLong() > 0;
    }, 5000));
    QCOMPARE(lastState(stateSpy), ConnectionState::Connected);

    client.disconnectFromHost();
}

void FaultIntegrationTest::splitFramesAreReassembled()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--fault"), QStringLiteral("split=4")}, &error),
             qPrintable(error));

    NetworkClient client;
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));
    QVERIFY(waitFor([&] { return client.telemetryQueue()->size() > 0; }, 4000));

    client.disconnectFromHost();
}

void FaultIntegrationTest::oversizeIsFatal()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--fault"), QStringLiteral("oversize")}, &error),
             qPrintable(error));

    NetworkClient client;
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);
    QSignalSpy errorSpy(&client, &NetworkClient::connectionError);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));
    QVERIFY(waitFor([&] { return !errorSpy.isEmpty(); }, 4000));
    QVERIFY(errorSpy.first().at(0).toString().contains(QStringLiteral("协议流错误")));

    client.disconnectFromHost();
}

void FaultIntegrationTest::alarmRaiseAndClear()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--fault"), QStringLiteral("alarm=cycle")}, &error),
             qPrintable(error));

    NetworkClient client;
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);
    QSignalSpy alarmSpy(&client, &NetworkClient::alarmReceived);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));
    QVERIFY(waitFor([&] { return alarmSpy.count() >= 2; }, 4000));

    const Alarm raised = alarmSpy.at(0).at(0).value<Alarm>();
    const Alarm cleared = alarmSpy.at(1).at(0).value<Alarm>();
    QCOMPARE(static_cast<int>(raised.state), static_cast<int>(AlarmState::Raised));
    QCOMPARE(static_cast<int>(cleared.state), static_cast<int>(AlarmState::Cleared));
    QCOMPARE(raised.alarmId, cleared.alarmId);

    client.disconnectFromHost();
}

void FaultIntegrationTest::telemetryPersistsAndQueriesHistory()
{
    SimulatorProcess simulator;
    QString error;
    QVERIFY2(simulator.start({QStringLiteral("--rate"), QStringLiteral("100")}, &error),
             qPrintable(error));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString dbPath = directory.filePath(QStringLiteral("integration.db"));

    NetworkClient client;
    StorageClient storage(dbPath, client.storageTelemetryQueue());
    QSignalSpy stateSpy(&client, &NetworkClient::connectionStateChanged);

    client.connectToHost(QStringLiteral("127.0.0.1"), simulator.port());
    QVERIFY(waitFor([&] { return lastState(stateSpy) == ConnectionState::Connected; }, 5000));
    QTest::qWait(2200); // 至少跨越一次存储批量提交窗口

    client.disconnectFromHost();
    storage.shutdown();

    QVERIFY2(countRows(dbPath, QStringLiteral("telemetry")) > 0, "遥测未写入数据库");

    HistoryRepository repository(dbPath);
    QString openError;
    QVERIFY2(repository.open(&openError), qPrintable(openError));
    HistoryQuery query;
    query.fromMs = 0;
    query.toMs = QDateTime::currentMSecsSinceEpoch() + 1000;
    query.limit = 10;
    const HistoryPage page = repository.query(query);
    QVERIFY2(page.ok(), qPrintable(page.error));
    QVERIFY(!page.rows.isEmpty());
}

QTEST_GUILESS_MAIN(FaultIntegrationTest)

#include "test_fault_integration.moc"