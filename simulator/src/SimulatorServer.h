#pragma once

#include <QtCore/QObject>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>

namespace devicescope::simulator {

// 故障注入参数：默认全部关闭，正常业务路径不受影响。
struct FaultConfig {
    int delayMs = 0;        // 每个出站帧延迟发送（毫秒），0 表示不延迟
    int splitSegments = 1;  // 每个出站帧拆成 n 段发送，1 表示不拆分
    int crcErrors = 0;      // 接下来 n 个业务帧破坏负载 CRC
    int dropFrames = 0;     // 接下来 n 个业务帧直接丢弃
    bool disconnect = false; // 握手成功后主动断开连接
    bool oversize = false;   // 握手后发送一次长度字段超限的报文头
    bool alarmCycle = false; // 握手后立即产生报警，1 秒后清除
};

struct SimulatorConfig {
    QHostAddress address = QHostAddress::LocalHost;
    quint16 port = 9000;
    int rateHz = 10;
    quint32 seed = 1;
    FaultConfig fault;
};

// 监听 TCP 端口，为每个连接创建一个 SimulatorSession。
class SimulatorServer final : public QObject
{
    Q_OBJECT

public:
    explicit SimulatorServer(SimulatorConfig config, QObject *parent = nullptr);

    bool listen();
    quint16 port() const;
    void stop();

private:
    void onNewConnection();

    SimulatorConfig m_config;
    QTcpServer m_server;
    quint32 m_nextSessionId = 1;
};

} // namespace devicescope::simulator