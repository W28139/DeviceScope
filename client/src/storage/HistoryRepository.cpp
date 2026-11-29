#include "storage/HistoryRepository.h"

#include <QtCore/QAtomicInt>
#include <QtCore/QDateTime>
#include <QtCore/QStringList>
#include <QtSql/QSqlError>
#include <QtSql/QSqlQuery>

#include <utility>

namespace devicescope::client {

namespace {

constexpr int kMaxPageSize = 1000;

// 与 StorageWorker 的连接名区分开，避免跨线程共享同一个连接。
QAtomicInt connectionCounter{0};

// 状态文本：存储库不依赖 Widgets，无法复用 MainWindow 里的映射，这里保留一份。
QString deviceStateText(devicescope::protocol::DeviceState state)
{
    switch (state) {
    case devicescope::protocol::DeviceState::Idle:
        return QStringLiteral("空闲");
    case devicescope::protocol::DeviceState::Running:
        return QStringLiteral("运行中");
    case devicescope::protocol::DeviceState::Stopped:
        return QStringLiteral("已停止");
    case devicescope::protocol::DeviceState::Fault:
        return QStringLiteral("故障");
    }
    return QStringLiteral("未知");
}

QString formatTimestamp(quint64 timestampMs)
{
    return QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(timestampMs))
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

// CSV 字段仅含分隔符、引号或换行时才需要加引号并转义。
QString csvField(const QString &value)
{
    if (!value.contains(QLatin1Char(',')) && !value.contains(QLatin1Char('"'))
        && !value.contains(QLatin1Char('\n')) && !value.contains(QLatin1Char('\r'))) {
        return value;
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"") + escaped + QStringLiteral("\"");
}

// 将一组字段拼接为一行符合 CSV 格式的字符串
QString csvLine(const QStringList &fields)
{
    QStringList escaped;
    escaped.reserve(fields.size());
    for (const QString &field : fields) {
        escaped.append(csvField(field));
    }
    return escaped.join(QLatin1Char(',')) + QStringLiteral("\r\n");
}

} // namespace

HistoryRepository::HistoryRepository(QString dbPath)
    : m_dbPath(std::move(dbPath))
{
}

HistoryRepository::~HistoryRepository()
{
    close();
}

bool HistoryRepository::open(QString *error)
{
    if (m_open) {
        return true;
    }

    if (!QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE"))) {
        if (error != nullptr) {
            *error = QStringLiteral("SQLite 驱动不可用");
        }
        return false;
    }

    // 为每个连接生成唯一名称
    const QString connectionName = QStringLiteral("devicescope_history_%1")
                                       .arg(connectionCounter.fetchAndAddOrdered(1));
    // 以指定连接名注册一个新的 SQLite 数据库连接
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    db.setDatabaseName(m_dbPath);   // 指向历史数据库文件
    if (!db.open()) {
        const QString message
            = QStringLiteral("打开历史数据库失败: %1").arg(db.lastError().text());
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }

    // 只读连接：busy_timeout 限制等锁时间，query_only 防止误写。
    QString pragmaError;
    {
        QSqlQuery query(db);
        for (const char *pragma : {"PRAGMA busy_timeout=500", "PRAGMA query_only=ON"}) {
            if (!query.exec(QString::fromLatin1(pragma))) {
                pragmaError = query.lastError().text();
                break;
            }
        }
    }
    if (!pragmaError.isEmpty()) {
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        if (error != nullptr) {
            *error = QStringLiteral("设置历史连接参数失败: %1").arg(pragmaError);
        }
        return false;
    }

    m_connectionName = connectionName;
    m_db = db;
    m_open = true;
    return true;
}

void HistoryRepository::close()
{
    if (!m_open && m_connectionName.isEmpty()) {
        return;
    }
    if (m_db.isValid()) {
        m_db.close();
    }
    // removeDatabase 前先让成员和局部对象放弃对连接的引用。
    m_db = QSqlDatabase();
    // 连接名非空则从 Qt 连接池中移除，并清空成员，防止重复移除
    if (!m_connectionName.isEmpty()) {
        QSqlDatabase::removeDatabase(m_connectionName);
        m_connectionName.clear();
    }
    m_open = false;
}

HistoryPage HistoryRepository::query(const HistoryQuery &request) const
{
    HistoryPage page;
    if (!m_open) {
        page.error = QStringLiteral("历史数据库未打开");
        return page;
    }

    const int limit = qBound(1, request.limit, kMaxPageSize);
    const int offset = qMax(0, request.offset);

    QSqlQuery query(m_db);
    query.prepare(QStringLiteral(
        "SELECT ts, temperature, pressure, rpm, state FROM telemetry"
        " WHERE ts >= ? AND ts <= ?"
        " ORDER BY ts DESC, id DESC"
        " LIMIT ? OFFSET ?"));
    query.addBindValue(request.fromMs);
    query.addBindValue(request.toMs);
    query.addBindValue(limit + 1); // 多取一行用来判断是否还有下一页
    query.addBindValue(offset);
    if (!query.exec()) {
        page.error = QStringLiteral("查询历史遥测失败: %1").arg(query.lastError().text());
        return page;
    }

    while (query.next()) {
        if (page.rows.size() >= limit) {
            page.hasMore = true;
            break;
        }
        devicescope::protocol::Telemetry sample;
        sample.timestampMs = static_cast<quint64>(query.value(0).toLongLong());
        sample.temperatureC = query.value(1).toFloat();
        sample.pressureKPa = query.value(2).toFloat();
        sample.rpm = query.value(3).toFloat();
        sample.deviceState
            = static_cast<devicescope::protocol::DeviceState>(query.value(4).toInt());
        page.rows.append(sample);
    }
    return page;
}

QByteArray HistoryRepository::toCsv(const QVector<devicescope::protocol::Telemetry> &rows)
{
    QString out;
    out.reserve(128 + rows.size() * 96);
    out += csvLine({QStringLiteral("时间"), QStringLiteral("温度 (°C)"),
                    QStringLiteral("压力 (kPa)"), QStringLiteral("转速 (rpm)"),
                    QStringLiteral("状态")});

    for (const devicescope::protocol::Telemetry &sample : rows) {
        out += csvLine({formatTimestamp(sample.timestampMs),
                        QString::number(sample.temperatureC, 'f', 1),
                        QString::number(sample.pressureKPa, 'f', 1),
                        QString::number(sample.rpm, 'f', 0),
                        deviceStateText(sample.deviceState)});
    }

    QByteArray csv;
    csv.reserve(1024 + out.size());
    csv.append("\xEF\xBB\xBF", 3); // UTF-8 BOM，便于 Excel 直接识别编码
    csv.append(out.toUtf8());
    return csv;
}

} // namespace devicescope::client
