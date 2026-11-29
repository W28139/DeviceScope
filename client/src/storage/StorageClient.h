#pragma once

#include "devicescope/protocol/Message.h"

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QThread>

namespace devicescope::client {

class StorageWorker;
class TelemetryQueue;

// 命令终态写入 commands.result 的取值；与协议 AckResult 分开，因为还包含超时和未发出。
enum class CommandResultCode : int {
    Ok = 0,
    Rejected = 1,
    Failed = 2,
    Timeout = 3,
    NotSent = 4,
};

// UI 线程中的存储门面：负责创建存储线程，并把关闭请求转交给 StorageWorker。
class StorageClient final : public QObject
{
    Q_OBJECT

public:
    // dbPath 为空时使用 defaultDatabasePath()。
    // telemetryQueue 为存储专用队列，由 NetworkClient 持有，可为空。
    explicit StorageClient(const QString &dbPath = QString(),
                           TelemetryQueue *telemetryQueue = nullptr,
                           QObject *parent = nullptr);
    ~StorageClient() override;

    void setDeviceId(quint16 deviceId); // 握手成功后设置当前设备 ID
    void storeAlarm(const devicescope::protocol::Alarm &alarm); // 报警产生/清除各写一行
    // commandType 使用 CommandId 的整数值；未知时传 -1，写入 NULL。
    void storeCommand(quint32 requestId, int commandType, CommandResultCode result,
                      qint64 latencyMs, const QString &message);
    void shutdown(); // 刷空并关闭数据库、退出存储线程（幂等）

    static QString defaultDatabasePath(); // QStandardPaths::AppDataLocation 下的 devicescope.db

signals:
    void storageReady(const QString &databasePath); // 数据库已打开、表结构就绪
    void storageError(const QString &message);      // 初始化、迁移或写入失败
    void statsChanged(quint64 writtenRows, quint64 droppedRows); // 已写入行数与队列丢弃数

private:
    QThread m_thread;
    StorageWorker *m_worker = nullptr;
    bool m_shutdown = false;
};

} // namespace devicescope::client