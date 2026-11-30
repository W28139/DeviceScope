#pragma once

#include "devicescope/protocol/Message.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QVector>
#include <QtSql/QSqlDatabase>

namespace devicescope::client {

// 分页查询参数：时间范围为闭区间（UTC 毫秒）。
struct HistoryQuery {
    qint64 fromMs = 0;
    qint64 toMs = 0;
    int limit = 100;  // 钳制到 [1, 1000]
    int offset = 0;   // 钳制到 >= 0
};

struct HistoryPage {
    QVector<devicescope::protocol::Telemetry> rows; // 已按时间倒序，最多 limit 行
    bool hasMore = false;                            // 是否还有下一页
    QString error;                                   // 空表示成功
    bool ok() const { return error.isEmpty(); }
};

// UI 线程专用的只读连接：与 StorageWorker 的写连接分离，WAL 下可并发读。
class HistoryRepository final
{
public:
    explicit HistoryRepository(QString dbPath);
    ~HistoryRepository();

    HistoryRepository(const HistoryRepository &) = delete;
    HistoryRepository &operator=(const HistoryRepository &) = delete;

    bool open(QString *error); // 幂等；失败时写入中文错误
    void close();              // 幂等
    bool isOpen() const { return m_open; }

    HistoryPage query(const HistoryQuery &request) const; // 同步执行，单页不超过 1000 行

    // UTF-8 BOM + 表头 + 各行，供 UI 写文件和测试断言复用。
    static QByteArray toCsv(const QVector<devicescope::protocol::Telemetry> &rows);

private:
    QString m_dbPath;
    QString m_connectionName;
    QSqlDatabase m_db;
    bool m_open = false;
};

} // namespace devicescope::client
