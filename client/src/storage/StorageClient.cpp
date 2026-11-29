#include "storage/StorageClient.h"

#include "storage/StorageWorker.h"

#include <QtCore/QDir>
#include <QtCore/QMetaObject>
#include <QtCore/QStandardPaths>

namespace devicescope::client {

StorageClient::StorageClient(const QString &dbPath, TelemetryQueue *telemetryQueue,
                             QObject *parent)
    : QObject(parent)
    , m_worker(new StorageWorker)
{
    const QString path = dbPath.isEmpty() ? defaultDatabasePath() : dbPath;

    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::started, m_worker,
            [this, path, telemetryQueue] { m_worker->start(path, telemetryQueue); });
    connect(m_worker, &StorageWorker::storageReady, this, &StorageClient::storageReady);
    connect(m_worker, &StorageWorker::storageError, this, &StorageClient::storageError);
    connect(m_worker, &StorageWorker::statsChanged, this, &StorageClient::statsChanged);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.start();
}

StorageClient::~StorageClient()
{
    shutdown();
}

// 以下方法都在 UI 线程被调用，通过 QueuedConnection 把实际工作投递到 StorageWorker 所在线程，
// 避免 SQLite 连接跨线程使用；参数按值捕获，投递前完成拷贝。
void StorageClient::setDeviceId(quint16 deviceId)
{
    QMetaObject::invokeMethod(m_worker, [this, deviceId] { m_worker->setDeviceId(deviceId); },
                              Qt::QueuedConnection);
}

void StorageClient::storeAlarm(const devicescope::protocol::Alarm &alarm)
{
    // alarm 按值捕获，结构体需要可拷贝；worker 线程里再执行落库
    QMetaObject::invokeMethod(m_worker, [this, alarm] { m_worker->storeAlarm(alarm); },
                              Qt::QueuedConnection);
}

void StorageClient::storeCommand(quint32 requestId, int commandType,
                                 CommandResultCode result, qint64 latencyMs,
                                 const QString &message)
{
    // result 在 lambda 内转 int，避免为 CommandResultCode 单独注册 meta type
    QMetaObject::invokeMethod(
        m_worker,
        [this, requestId, commandType, result, latencyMs, message] {
            m_worker->storeCommand(requestId, commandType, static_cast<int>(result),
                                   latencyMs, message);
        },
        Qt::QueuedConnection);
}

void StorageClient::shutdown()
{
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;

    if (m_thread.isRunning()) {
        QMetaObject::invokeMethod(m_worker, &StorageWorker::flushAndClose,
                                  Qt::QueuedConnection);
        m_thread.wait(5000);
        if (m_thread.isRunning()) {
            m_thread.quit();
            m_thread.wait();
        }
    }
    m_worker = nullptr;
}

QString StorageClient::defaultDatabasePath()
{
    QString directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (directory.isEmpty()) {
        directory = QDir::currentPath();
    }
    return QDir(directory).filePath(QStringLiteral("devicescope.db"));
}

} // namespace devicescope::client