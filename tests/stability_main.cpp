// 稳定性测试程序：单设备 100 Hz 运行，定时记录 RSS、数据库大小、收包与丢弃计数。
// 默认运行 5 分钟并输出 CSV；CTest 里用 --seconds 5 做冒烟测试。
#include "network/NetworkClient.h"
#include "storage/StorageClient.h"
#include "SimulatorServer.h"

#include <QtCore/QCommandLineParser>
#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTextStream>
#include <QtCore/QTimer>
#include <QtNetwork/QHostAddress>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlQuery>

#include <cstdio>

using devicescope::client::NetworkClient;
using devicescope::client::StorageClient;
using devicescope::simulator::SimulatorConfig;
using devicescope::simulator::SimulatorServer;

namespace {

qint64 readRssKb()
{
#ifdef Q_OS_LINUX
    QFile status(QStringLiteral("/proc/self/status"));
    if (!status.open(QIODevice::ReadOnly)) {
        return -1;
    }
    for (const QByteArray &line : status.readAll().split('\n')) {
        if (line.startsWith("VmRSS:")) {
            return line.mid(6).trimmed().split(' ').first().toLongLong();
        }
    }
#endif
    return -1;
}

qint64 fileSize(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() ? info.size() : 0;
}

int countTelemetryRows(const QString &dbPath)
{
    int rows = -1;
    const QString connectionName = QStringLiteral("stability_verify");
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(dbPath);
        if (db.open()) {
            QSqlQuery query(db);
            if (query.exec(QStringLiteral("SELECT COUNT(*) FROM telemetry")) && query.next()) {
                rows = query.value(0).toInt();
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connectionName);
    return rows;
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("DeviceScope Stability"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("DeviceScope stability test"));
    parser.addHelpOption();
    const QCommandLineOption secondsOption(
        QStringLiteral("seconds"), QStringLiteral("Run duration in seconds."),
        QStringLiteral("n"), QStringLiteral("300"));
    const QCommandLineOption rateOption(
        QStringLiteral("rate"), QStringLiteral("Telemetry rate in Hz."),
        QStringLiteral("hz"), QStringLiteral("100"));
    const QCommandLineOption csvOption(
        QStringLiteral("csv"), QStringLiteral("CSV output path."),
        QStringLiteral("path"), QStringLiteral("stability.csv"));
    const QCommandLineOption dbOption(
        QStringLiteral("db"), QStringLiteral("Database path (recreated on every run)."),
        QStringLiteral("path"));
    parser.addOptions({secondsOption, rateOption, csvOption, dbOption});
    parser.process(app);

    bool ok = false;
    const int seconds = parser.value(secondsOption).toInt(&ok);
    if (!ok || seconds < 1 || seconds > 3600) {
        qCritical() << "invalid --seconds";
        return 2;
    }
    const int rate = parser.value(rateOption).toInt(&ok);
    if (!ok || rate < 1 || rate > 1000) {
        qCritical() << "invalid --rate";
        return 2;
    }

    QTemporaryDir temporaryDir;
    QString dbPath = parser.value(dbOption);
    if (dbPath.isEmpty()) {
        if (!temporaryDir.isValid()) {
            qCritical() << "cannot create temporary directory";
            return 1;
        }
        dbPath = temporaryDir.filePath(QStringLiteral("stability.db"));
    }
    QFile::remove(dbPath);
    QFile::remove(dbPath + QStringLiteral("-wal"));
    QFile::remove(dbPath + QStringLiteral("-shm"));

    SimulatorConfig config;
    config.address = QHostAddress::LocalHost;
    config.port = 0;
    config.rateHz = rate;
    config.seed = 1;

    SimulatorServer server(config);
    if (!server.listen()) {
        qCritical() << "simulator failed to listen";
        return 1;
    }

    NetworkClient client;
    StorageClient storage(dbPath, client.storageTelemetryQueue());

    quint64 frames = 0;
    quint64 uiSamples = 0;
    quint64 storageWritten = 0;
    quint64 storageDropped = 0;
    int handshakes = 0;
    int connectionErrors = 0;
    qint64 peakRssKb = 0;

    QObject::connect(&client, &NetworkClient::statsChanged, &app,
                     [&frames](quint64 receivedFrames) { frames = receivedFrames; });
    QObject::connect(&storage, &StorageClient::statsChanged, &app,
                     [&storageWritten, &storageDropped](quint64 written, quint64 dropped) {
                         storageWritten = written;
                         storageDropped = dropped;
                     });
    QObject::connect(&client, &NetworkClient::handshakeSucceeded, &app,
                     [&handshakes](quint16, const QString &) { ++handshakes; });
    QObject::connect(&client, &NetworkClient::connectionError, &app,
                     [&connectionErrors](const QString &) { ++connectionErrors; });

    QFile csvFile(parser.value(csvOption));
    if (!csvFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        qCritical() << "cannot open CSV:" << csvFile.fileName();
        return 1;
    }
    QTextStream csv(&csvFile);
    csv << "elapsed_s,rss_kb,db_bytes,received_frames,ui_samples,ui_dropped,"
           "storage_written,storage_dropped,queue_size\n";

    QElapsedTimer elapsed;
    elapsed.start();

    const auto writeRow = [&] {
        const qint64 dbBytes = fileSize(dbPath) + fileSize(dbPath + QStringLiteral("-wal"));
        const qint64 rssKb = readRssKb();
        peakRssKb = qMax(peakRssKb, rssKb);
        csv << (elapsed.elapsed() / 1000) << ',' << rssKb << ',' << dbBytes << ',' << frames
            << ',' << uiSamples << ',' << client.telemetryQueue()->droppedCount() << ','
            << storageWritten << ',' << storageDropped << ','
            << client.telemetryQueue()->size() << '\n';
        csv.flush();
        std::fprintf(stdout,
                     "t=%llds rss=%lldkB db=%lldB frames=%llu ui=%llu ui_dropped=%llu "
                     "written=%llu storage_dropped=%llu\n",
                     static_cast<long long>(elapsed.elapsed() / 1000),
                     static_cast<long long>(rssKb), static_cast<long long>(dbBytes),
                     static_cast<unsigned long long>(frames),
                     static_cast<unsigned long long>(uiSamples),
                     static_cast<unsigned long long>(client.telemetryQueue()->droppedCount()),
                     static_cast<unsigned long long>(storageWritten),
                     static_cast<unsigned long long>(storageDropped));
        std::fflush(stdout);
    };

    QTimer drainTimer;
    drainTimer.setInterval(50);
    QObject::connect(&drainTimer, &QTimer::timeout, &app, [&client, &uiSamples] {
        while (true) {
            const auto batch = client.telemetryQueue()->drain(1024);
            if (batch.isEmpty()) {
                break;
            }
            uiSamples += static_cast<quint64>(batch.size());
        }
    });

    QTimer sampleTimer;
    sampleTimer.setInterval(10000);
    QObject::connect(&sampleTimer, &QTimer::timeout, &app, writeRow);

    writeRow();
    drainTimer.start();
    sampleTimer.start();
    client.connectToHost(QStringLiteral("127.0.0.1"), server.port());

    QTimer::singleShot(seconds * 1000, &app, [&] {
        drainTimer.stop();
        sampleTimer.stop();

        while (true) { // 模拟 UI 最后一次取数
            const auto batch = client.telemetryQueue()->drain(4096);
            if (batch.isEmpty()) {
                break;
            }
            uiSamples += static_cast<quint64>(batch.size());
        }

        client.disconnectFromHost();
        storage.shutdown();
        QCoreApplication::processEvents(); // 接收 StorageWorker 最后的统计信号
        server.stop();

        writeRow();
        const int dbRows = countTelemetryRows(dbPath);

        std::fprintf(stdout,
                     "SUMMARY seconds=%d rate=%d handshakes=%d errors=%d frames=%llu "
                     "ui_samples=%llu ui_dropped=%llu storage_written=%llu "
                     "storage_dropped=%llu db_rows=%d peak_rss_kb=%lld csv=%s\n",
                     seconds, rate, handshakes, connectionErrors,
                     static_cast<unsigned long long>(frames),
                     static_cast<unsigned long long>(uiSamples),
                     static_cast<unsigned long long>(client.telemetryQueue()->droppedCount()),
                     static_cast<unsigned long long>(storageWritten),
                     static_cast<unsigned long long>(storageDropped), dbRows,
                     static_cast<long long>(peakRssKb),
                     qPrintable(csvFile.fileName()));
        std::fflush(stdout);
        csv.flush();

        const bool passed = frames > 0 && dbRows > 0;
        app.exit(passed ? 0 : 1);
    });

    return app.exec();
}