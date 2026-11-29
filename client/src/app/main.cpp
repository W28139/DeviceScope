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
    parser.addOption(dbOption);
    parser.process(app);

    MainWindow window(parser.value(dbOption));
    window.show();

    return app.exec();
}