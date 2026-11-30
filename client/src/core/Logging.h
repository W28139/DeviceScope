#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QFile>
#include <QtCore/QLoggingCategory>
#include <QtCore/QObject>
#include <QtCore/QString>

namespace devicescope::client {

// 客户端日志分类：app.sim 由模拟器侧持有，这里不重复定义，只做声明
Q_DECLARE_LOGGING_CATEGORY(lcNet)
Q_DECLARE_LOGGING_CATEGORY(lcProto)
Q_DECLARE_LOGGING_CATEGORY(lcDb)
Q_DECLARE_LOGGING_CATEGORY(lcUi)

// 与 QtMsgType 一一对应，但不能直接用 QtMsgType 的整数值排序：
// Qt 6 中 QtInfoMsg 排在 QtFatalMsg 之后。
enum class LogLevel : int {
    Debug = 0,
    Info = 1,
    Warning = 2,
    Critical = 3,
};

// 传给日志页的一条记录。
struct LogEntry {
    QString time;      // "yyyy-MM-dd HH:mm:ss.zzz"
    LogLevel level = LogLevel::Info;
    QString category;  // "app.net" 等
    QString message;
};

// 单个日志文件，超过 maxBytes 时滚动一次，保留 app.log 和 app.log.1。
// 自身不加锁，由调用方（message handler）保证线程安全。
class RotatingFileSink final
{
public:
    static constexpr qint64 kDefaultMaxBytes = 5 * 1024 * 1024;

    explicit RotatingFileSink(QString filePath, qint64 maxBytes = kDefaultMaxBytes);
    ~RotatingFileSink();

    RotatingFileSink(const RotatingFileSink &) = delete;
    RotatingFileSink &operator=(const RotatingFileSink &) = delete;

    bool open(QString *error = nullptr);
    bool writeLine(const QByteArray &line); // line 不含换行，写入时补 '\n'
    void close();

    bool isOpen() const { return m_file.isOpen(); }
    QString filePath() const { return m_filePath; }

private:
    bool roll();

    QString m_filePath;
    qint64 m_maxBytes;
    qint64 m_size = 0;
    QFile m_file;
};

// UI 日志页的事件入口：message handler 在任意线程投递，LogHub 在 UI 线程发信号。
class LogHub final : public QObject
{
    Q_OBJECT

public:
    static LogHub *instance();
    void publish(const LogEntry &entry);

signals:
    void entryAdded(const devicescope::client::LogEntry &entry);

private:
    explicit LogHub(QObject *parent = nullptr);
};

// 安装自定义 QtMessageHandler：控制台 + 文件。可重复调用（只替换文件目标）。
void installLogging(const QString &filePath, qint64 maxBytes = RotatingFileSink::kDefaultMaxBytes);
// 恢复安装前的 handler 并关闭文件；main 退出和测试 cleanup 调用。
void uninstallLogging();

// 只调整 app.* 的级别，不影响 Qt 内部日志。level 非法时返回 false。
bool applyLogLevel(const QString &level);

// AppDataLocation/logs/app.log；目录不可用时退回当前目录。
QString defaultLogPath();

} // namespace devicescope::client