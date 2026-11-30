#pragma once

#include "devicescope/protocol/Message.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QVector>
#include <QtSql/QSqlDatabase>

class QTimer;

namespace devicescope::client {

class TelemetryQueue;

// 运行在独立线程中的存储对象：QSqlDatabase 的创建、使用和关闭都发生在这里。
class StorageWorker final : public QObject
{
    Q_OBJECT

public slots:
    void start(const QString &dbPath, TelemetryQueue *telemetryQueue); // 打开库、迁移、启动批量写入
    void setDeviceId(quint16 deviceId);                                // 当前会话的设备 ID
    void storeAlarm(const devicescope::protocol::Alarm &alarm);        // 报警产生/清除各写一行
    // commandType 为 CommandId 整数值，-1 表示未知；latencyMs < 0 写 NULL。
    void storeCommand(quint32 requestId, int commandType, int result,
                      qint64 latencyMs, const QString &message);
    void flushAndClose();                                              // 刷空队列、提交并退出线程

signals:
    void storageReady(const QString &databasePath); // 数据库已打开、表结构就绪
    void storageError(const QString &message);      // 初始化、迁移或写入失败
    void statsChanged(quint64 writtenRows, quint64 droppedRows); // 已写入行数与队列丢弃数

private:
    bool openDatabase(const QString &dbPath); // 创建连接并设置 PRAGMA
    bool migrate();                           // 按版本号执行迁移
    bool migrateToVersion1();                 // 建表、建索引、写入版本号
    bool applyRetention();                    // 启动时删除 7 天前的遥测
    int schemaVersion() const;                // 读取当前版本；表不存在时返回 0
    void closeDatabase();                     // 关闭并移除连接

    void onTick();                            // 定时从队列取数据，满足条件时提交
    void drainQueue(int maxSamples);          // 取出队列数据追加到缓冲
    bool flushBuffer();                       // 单事务写入缓冲区的全部遥测
    void reportError(const QString &message); // 同时写 app.db 日志并通知 UI

    TelemetryQueue *m_telemetry = nullptr;    // 存储专用队列，由 NetworkClient 持有
    QTimer *m_flushTimer = nullptr;           // 100 ms 取数定时器，运行在存储线程
    QVector<devicescope::protocol::Telemetry> m_buffer; // 待写入的遥测
    QElapsedTimer m_batchClock;               // 从缓冲区第一行开始计时
    quint16 m_deviceId = 0;
    quint64 m_writtenRows = 0;

    QSqlDatabase m_db;
    QString m_connectionName;
};

} // namespace devicescope::client