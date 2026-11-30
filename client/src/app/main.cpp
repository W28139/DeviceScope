#include "core/Logging.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("DeviceScope"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    QCoreApplication::setOrganizationName(QStringLiteral("DeviceScope"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("DeviceScope desktop client"));
    parser.addHelpOption();
    const QCommandLineOption dbOption(
        {QStringLiteral("d"), QStringLiteral("db")},
        QStringLiteral("数据库文件路径，默认为应用数据目录下的 devicescope.db。"),
        QStringLiteral("path"));
    const QCommandLineOption logLevelOption(
        QStringLiteral("log-level"),
        QStringLiteral("日志级别: debug, info, warning, critical；debug 会输出报文十六进制。"),
        QStringLiteral("level"), QStringLiteral("info"));
    parser.addOptions({dbOption, logLevelOption});
    parser.process(app);

    devicescope::client::installLogging(devicescope::client::defaultLogPath());
    if (!devicescope::client::applyLogLevel(parser.value(logLevelOption))) {
        qCritical() << "invalid log level:" << parser.value(logLevelOption);
        devicescope::client::uninstallLogging();
        return 2;
    }

    MainWindow window(parser.value(dbOption));
    window.show();

    const int result = app.exec();
    devicescope::client::uninstallLogging();
    return result;
}