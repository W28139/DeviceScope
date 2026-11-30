#include "core/Logging.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QMetaObject>
#include <QtCore/QMutex>
#include <QtCore/QMutexLocker>
#include <QtCore/QStandardPaths>

#include <cstdio>
#include <memory>
#include <utility>

namespace devicescope::client {

// 定义日志分类（category），给不同模块的日志打标签、独立控制级别
Q_LOGGING_CATEGORY(lcNet,   "app.net")    // 网络层日志，标签 app.net
Q_LOGGING_CATEGORY(lcProto, "app.proto")  // 协议层日志，标签 app.proto
Q_LOGGING_CATEGORY(lcDb,    "app.db")     // 数据库日志，标签 app.db
Q_LOGGING_CATEGORY(lcUi,    "app.ui")     // UI 层日志，标签 app.ui


namespace {

QMutex g_mutex;                                          // 保护下面这些全局状态的互斥锁
std::unique_ptr<RotatingFileSink> g_sink;                // 轮转文件输出端(sink),持有即管理生命周期
QtMessageHandler g_previousHandler = nullptr;            // 保存 Qt 原有的 message handler,便于链式转发
bool g_installed = false;                                // 标记自定义 handler 是否已安装,防重复安装
thread_local bool t_inHandler = false;                   // 每线程标记"是否正在 handler 内",防递归/重入

LogLevel toLogLevel(QtMsgType type)
{
    switch (type) {
    case QtDebugMsg:
        return LogLevel::Debug;
    case QtInfoMsg:
        return LogLevel::Info;
    case QtWarningMsg:
        return LogLevel::Warning;
    case QtCriticalMsg:
    case QtFatalMsg:
        return LogLevel::Critical;
    }
    return LogLevel::Info;
}

QString levelText(LogLevel level)
{
    switch (level) {
    case LogLevel::Debug:
        return QStringLiteral("DEBUG");
    case LogLevel::Info:
        return QStringLiteral("INFO ");
    case LogLevel::Warning:
        return QStringLiteral("WARN ");
    case LogLevel::Critical:
        return QStringLiteral("CRIT ");
    }
    return QStringLiteral("INFO ");
}

LogEntry makeEntry(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    LogEntry entry;
    entry.time = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    entry.level = toLogLevel(type);
    entry.category = QString::fromLatin1(context.category != nullptr ? context.category : "default");
    entry.message = message;
    return entry;
}

QByteArray formatLine(const LogEntry &entry)
{
    return QStringLiteral("%1 [%2] [%3] %4")
        .arg(entry.time, levelText(entry.level), entry.category, entry.message)
        .toUtf8();
}

void writeConsole(const QByteArray &line)
{
    std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stderr);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

// t_inHandler 是防止同一线程在 messageHandler 里又触发 messageHandler（递归）
// g_mutex 解决的是:线程 A 和线程 B 同时写 sink / 控制台时的数据竞争。
void messageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    // 重入保护：若本线程已在 handler 内（比如写文件时又触发日志），
    // 只打到控制台、直接返回，避免无限递归。
    if (t_inHandler) {
        writeConsole(message.toUtf8());
        return;
    }
    t_inHandler = true;

    // 把 Qt 日志转成自定义结构，并格式化成一行文本
    const LogEntry entry = makeEntry(type, context, message);
    const QByteArray line = formatLine(entry);
    {
        // 加锁保护控制台/文件这两个共享输出端
        QMutexLocker locker(&g_mutex);
        writeConsole(line);        // 输出到控制台
        if (g_sink) {
            g_sink->writeLine(line);  // 输出到轮转文件
        }
    }

    // 解锁后复位重入标记（后续投递可能涉及其他代码路径）
    t_inHandler = false;

    // 锁外投递到 UI 线程；只推送 app.*，避免 Qt 内部消息刷爆日志页。
    if (QCoreApplication::instance() != nullptr
        && entry.category.startsWith(QLatin1String("app."))) {
        LogHub *hub = LogHub::instance();
        QMetaObject::invokeMethod(
            hub, [hub, entry] { hub->publish(entry); }, Qt::QueuedConnection);
    }
}

} // namespace

RotatingFileSink::RotatingFileSink(QString filePath, qint64 maxBytes)
    : m_filePath(std::move(filePath))
    , m_maxBytes(maxBytes > 0 ? maxBytes : kDefaultMaxBytes)
{
}

RotatingFileSink::~RotatingFileSink()
{
    close();
}

bool RotatingFileSink::open(QString *error)
{
    const QFileInfo info(m_filePath);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error != nullptr) {
            *error = QStringLiteral("无法创建日志目录: %1").arg(info.absolutePath());
        }
        return false;
    }

    m_file.setFileName(m_filePath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (error != nullptr) {
            *error = QStringLiteral("无法打开日志文件 %1: %2")
                         .arg(m_filePath, m_file.errorString());
        }
        return false;
    }
    m_size = m_file.size();

    // 上次运行退出时文件已超限：先滚动，避免继续往超大文件追加。
    if (m_size >= m_maxBytes) {
        roll();
    }
    return true;
}

bool RotatingFileSink::writeLine(const QByteArray &line)
{
    if (!m_file.isOpen()) {
        return false;
    }

    const qint64 needed = line.size() + 1;
    if (m_size > 0 && m_size + needed > m_maxBytes) {
        if (!roll()) {
            // 滚动失败时继续写当前文件，宁可超限也不丢日志。
        }
    }

    if (m_file.write(line) != line.size()) {
        return false;
    }
    if (m_file.write("\n", 1) != 1) {
        return false;
    }
    m_file.flush();
    m_size += needed;
    return true;
}

void RotatingFileSink::close()
{
    if (m_file.isOpen()) {
        m_file.flush();
        m_file.close();
    }
    m_size = 0;
}

bool RotatingFileSink::roll()
{
    // 先把缓冲刷盘并关闭当前文件，后续才能安全重命名
    m_file.flush();
    m_file.close();

    // 备份文件名固定为 "<原文件>.1"，只保留一代
    const QString backupPath = m_filePath + QStringLiteral(".1");
    QFile::remove(backupPath); // Windows 上 rename 要求目标不存在

    // 把当前文件改名为备份文件
    if (!QFile::rename(m_filePath, backupPath)) {
        // 回退为继续追加原文件，保证不丢日志。
        // rename 失败（如被占用）时不滚动了，重新打开原文件继续追加
        m_file.setFileName(m_filePath);
        if (m_file.open(QIODevice::WriteOnly | QIODevice::Append)) {
            m_size = m_file.size(); // 同步记录当前大小，供后续判断是否需要滚动
        }
        return false;
    }

    // rename 成功：重建一个新的空文件（Truncate 清空），从头开始写
    m_file.setFileName(m_filePath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_size = 0;   // 打开失败，大小状态归零（下次写会重试/open 由 writeLine 处理）
        return false;
    }
    m_size = 0;       // 新文件大小为 0
    return true;
}

LogHub::LogHub(QObject *parent)
    : QObject(parent)
{
}

LogHub *LogHub::instance()
{
    // 故意不销毁：避免静态析构顺序晚于 QCoreApplication 导致问题。
    static LogHub *hub = new LogHub;
    return hub;
}

void LogHub::publish(const LogEntry &entry)
{
    emit entryAdded(entry);
}

void installLogging(const QString &filePath, qint64 maxBytes)
{
    (void)LogHub::instance(); // 必须在 UI 主线程先创建，保证信号投递目标线程正确

    QMutexLocker locker(&g_mutex);
    if (!g_installed) {
        g_previousHandler = qInstallMessageHandler(messageHandler);
        g_installed = true;
    }

    if (g_sink) {
        g_sink->close();
    }
    auto sink = std::make_unique<RotatingFileSink>(filePath, maxBytes);
    QString error;
    if (sink->open(&error)) {
        g_sink = std::move(sink);
    } else {
        g_sink.reset();
        writeConsole(QStringLiteral("log file open failed: %1").arg(error).toUtf8());
    }
}

void uninstallLogging()
{
    QMutexLocker locker(&g_mutex);
    if (g_sink) {
        g_sink->close();
        g_sink.reset();
    }
    if (g_installed) {
        qInstallMessageHandler(g_previousHandler);
        g_previousHandler = nullptr;
        g_installed = false;
    }
}

bool applyLogLevel(const QString &level)
{
    const QString normalized = level.trimmed().toLower();
    if (normalized == QLatin1String("debug")) {
        QLoggingCategory::setFilterRules(QStringLiteral("app.*.debug=true"));
    } else if (normalized == QLatin1String("info")) {
        QLoggingCategory::setFilterRules(QStringLiteral("app.*.debug=false"));
    } else if (normalized == QLatin1String("warning")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("app.*.debug=false\napp.*.info=false"));
    } else if (normalized == QLatin1String("critical")) {
        QLoggingCategory::setFilterRules(QStringLiteral(
            "app.*.debug=false\napp.*.info=false\napp.*.warning=false"));
    } else {
        return false;
    }
    return true;
}

QString defaultLogPath()
{
    QString directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (directory.isEmpty()) {
        directory = QDir::currentPath();
    }
    return QDir(directory).filePath(QStringLiteral("logs/app.log"));
}

} // namespace devicescope::client