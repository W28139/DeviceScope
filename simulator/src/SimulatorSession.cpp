#include "SimulatorSession.h"

#include "Logging.h"

#include "devicescope/protocol/Codec.h"
#include "devicescope/protocol/Crc32.h"
#include "devicescope/protocol/Message.h"

#include <QtCore/QDataStream>
#include <QtCore/QDateTime>
#include <QtCore/QLoggingCategory>
#include <QtNetwork/QTcpSocket>  

namespace devicescope::simulator {

using namespace devicescope::protocol;  

SimulatorSession::SimulatorSession(QTcpSocket *socket, const SimulatorConfig &config,
                                   quint32 id, QObject *parent)
    : QObject(parent)  // 以父对象管理生命周期
    , m_socket(socket)  // 保存连接
    , m_device(config.seed)  // 用配置种子初始化设备模型
    , m_fault(config.fault)  // 复制故障配置，计数在会话内消耗
    , m_rateHz(config.rateHz)  // 保存遥测频率
    , m_id(id)  // 保存会话 ID
{
    m_socket->setParent(this);  // 让 socket 随会话一起析构

    connect(m_socket, &QTcpSocket::readyRead, this, &SimulatorSession::onReadyRead);  // 可读就解析
    connect(m_socket, &QTcpSocket::disconnected, this, [this] {  // 断开时清理
        m_telemetryTimer.stop();  // 停止遥测定时器
        qCInfo(lcSimulator) << "session" << m_id << "disconnected";  // 记录断开日志
        deleteLater();  // 延后删除自身
    });

    m_telemetryTimer.setInterval(1000 / m_rateHz);  // 按频率设置周期，10Hz -> 100ms
    connect(&m_telemetryTimer, &QTimer::timeout, this, &SimulatorSession::onTelemetryTick);  // 到期发遥测
}

quint32 SimulatorSession::id() const
{
    return m_id;  // 返回会话 ID
}

void SimulatorSession::close()
{
    m_telemetryTimer.stop();  // 先停定时器，避免关闭后还发
    m_closing = true;  // 标记正在关闭，onReadyRead 会丢弃数据
    if (m_socket != nullptr) {
        m_socket->disconnectFromHost();  // 优雅断开
    }
}

void SimulatorSession::onReadyRead()
{
    if (m_closing) {  // 关闭中不再处理
        m_socket->readAll();  // 把数据读掉丢弃
        return;
    }

    const QByteArray data = m_socket->readAll();  // 取出本次到达的所有字节
    m_decoder.append(data);  // 追加到解码器缓冲区

    DecodedMessage message;
    while (true) {  // 尽可能多解析，直到半包/出错/关闭
        const StreamStatus status = m_decoder.next(message);  // 尝试解出一帧
        if (status == StreamStatus::Message) {  // 成功解出一帧
            handleMessage(message);  // 分发处理
            if (m_closing) {  // 处理中可能触发关闭
                return;
            }
            continue;  // 继续解下一帧
        }
        if (status == StreamStatus::BadPacket) {  // 坏包已由解码器丢弃/重同步
            qCWarning(lcSimulator) << "session" << m_id << "dropped bad packet";  // 记录后继续
            continue;
        }
        if (status == StreamStatus::NeedMoreData) {  // 半包，等更多数据
            break;
        }
        if (status == StreamStatus::UnsupportedVersion) {  // 版本不支持
            qCWarning(lcSimulator) << "session" << m_id << "unsupported protocol version";
            sendError(0, 1, QStringLiteral("unsupported protocol version"));  // 回错误
            close();  // 关闭连接
            return;
        }
        qCWarning(lcSimulator) << "session" << m_id << "fatal stream error";  // 致命错误
        close();  // 关闭连接
        return;
    }
}

void SimulatorSession::handleMessage(const DecodedMessage &message)
{
    const MessageType type = message.header.type;  // 报文头里的消息类型

    if (!m_handshaken) {  // 未握手阶段
        if (type != MessageType::Hello) {  // 第一条必须是 HELLO
            sendError(message.header.requestId, 2, QStringLiteral("expected HELLO"));
            close();
            return;
        }

        const auto request = decodeHelloRequest(message.payload);  // 解码 HELLO 请求
        if (!request.hasValue()) {  // 解码失败
            sendError(message.header.requestId, 3, QStringLiteral("malformed HELLO"));
            close();
            return;
        }

        const HelloResponse response{1, QStringLiteral("DS-SIM-01"), 0x1u, AckResult::Ok};  // 构造响应
        const auto payload = encodeHelloResponse(response);  // 编码响应体
        if (!payload.hasValue()) {  // 编码失败
            close();
            return;
        }
        sendFrame(MessageType::Hello, kFlagResponse, message.header.requestId, payload.value());  // 发响应
        m_handshaken = true;  // 标记握手完成
        qCInfo(lcSimulator) << "session" << m_id << "handshake from"
                            << request.value().clientName;  // 记录客户端名
        m_telemetryTimer.start();  // 握手后开始周期发遥测

        if (m_fault.alarmCycle) {  // 强制产生一条报警，1 秒后清除
            sendForcedAlarm(AlarmState::Raised, QStringLiteral("强制过温报警"));
            QTimer::singleShot(1000, this, [this] {
                if (!m_closing) {
                    sendForcedAlarm(AlarmState::Cleared, QStringLiteral("强制报警清除"));
                }
            });
        }
        if (m_fault.disconnect) {  // 握手完成后主动断开，用于验证客户端重连
            qCWarning(lcSimulator) << "session" << m_id << "fault: disconnect after handshake";
            QTimer::singleShot(200, this, [this] { close(); });
        }
        return;
    }

    switch (type) {  // 已握手，按类型分发
    case MessageType::Heartbeat:  // 心跳
        sendFrame(MessageType::Heartbeat, kFlagResponse, message.header.requestId,
                  message.payload);  // 原样回显 payload
        break;

    case MessageType::Command: {  // 控制命令
        const auto command = decodeCommand(message.payload);  // 解码命令
        if (!command.hasValue()) {  // 解码失败
            sendError(message.header.requestId, 4, QStringLiteral("malformed COMMAND"));
            return;
        }

        QString text;
        AckResult result = AckResult::Ok;
        const DeviceState current = m_device.state();  // 命令执行前的设备状态
        switch (command.value().commandId) {  // 根据命令 ID 操作设备模型
        case CommandId::Start:
            if (current == DeviceState::Running) {  // 已在运行，拒绝重复启动
                result = AckResult::Rejected;
                text = QStringLiteral("设备已在运行");
            } else {
                m_device.start();
                text = QStringLiteral("已启动");
            }
            break;
        case CommandId::Stop:
            if (current != DeviceState::Running) {  // 未运行，停止无意义
                result = AckResult::Rejected;
                text = QStringLiteral("设备未运行");
            } else {
                m_device.stop();
                text = QStringLiteral("已停止");
            }
            break;
        case CommandId::Reset:
            m_device.reset();  // 复位幂等，任意状态都允许
            text = QStringLiteral("已复位");
            break;
        }

        const CommandAck ack{command.value().commandId, result, text};  // 构造 ACK
        const auto payload = encodeCommandAck(ack);  // 编码 ACK
        if (payload.hasValue()) {
            sendFrame(MessageType::CommandAck, kFlagResponse, message.header.requestId,
                      payload.value());  // 发 ACK
        }
        qCInfo(lcSimulator) << "session" << m_id << "command" << text;  // 记录命令结果
        break;
    }

    case MessageType::Hello:  // 重复 HELLO
        qCWarning(lcSimulator) << "session" << m_id << "duplicate HELLO ignored";  // 忽略
        break;

    default:  // 未知类型
        qCWarning(lcSimulator) << "session" << m_id << "unknown message type"
                               << static_cast<int>(type);  // 记录
        break;
    }
}

void SimulatorSession::onTelemetryTick()
{
    if (!m_handshaken || m_closing) {  // 未握手或正在关闭则不发
        return;
    }

    if (m_fault.oversize && !m_oversizeSent) {  // 首次遥测时注入一次超长长度字段
        m_oversizeSent = true;
        sendOversizeOnce();
    }

    const quint64 timestampMs = static_cast<quint64>(QDateTime::currentMSecsSinceEpoch());  // 当前 UTC 毫秒
    const DeviceModel::Sample sample = m_device.sample(timestampMs);  // 采样一次

    const auto telemetryPayload = encodeTelemetry(sample.telemetry);  // 编码遥测
    if (telemetryPayload.hasValue()) {
        sendFrame(MessageType::Telemetry, kFlagNone, 0, telemetryPayload.value());  // 发遥测
    }

    if (sample.alarm.has_value()) {  // 采样同时产生报警
        const auto alarmPayload = encodeAlarm(*sample.alarm);  // 编码报警
        if (alarmPayload.hasValue()) {
            sendFrame(MessageType::Alarm, kFlagNone, 0, alarmPayload.value());  // 发报警
        }
    }
}

void SimulatorSession::sendFrame(MessageType type, quint16 flags, quint32 requestId,
                                 const QByteArray &payload)
{
    if (m_closing || m_socket == nullptr) {
        return;
    }

    const auto frame = encode(type, flags, requestId, payload);  // 编出完整报文（头+体）
    if (!frame.hasValue()) {  // 编码失败
        qCWarning(lcSimulator) << "session" << m_id << "encode failed";
        return;
    }
    QByteArray bytes = frame.value();

    // HELLO 响应不参与丢弃/CRC 故障，否则客户端永远无法完成握手。
    if (type != MessageType::Hello) {
        if (m_fault.dropFrames > 0) {
            --m_fault.dropFrames;
            qCWarning(lcSimulator) << "session" << m_id << "fault: drop frame";
            return;
        }
        if (m_fault.crcErrors > 0) {
            --m_fault.crcErrors;
            if (!bytes.isEmpty()) {  // 破坏最后一个字节（负载 CRC），客户端会丢弃整包
                bytes[bytes.size() - 1] = static_cast<char>(bytes.at(bytes.size() - 1) ^ 0x5A);
            }
            qCWarning(lcSimulator) << "session" << m_id << "fault: corrupt payload crc";
        }
    }

    if (m_fault.delayMs > 0) {  // 每帧独立延迟，保证延迟时长确定
        QTimer::singleShot(m_fault.delayMs, this, [this, bytes] {
            if (!m_closing) {
                writeBytes(bytes);
            }
        });
        return;
    }
    writeBytes(bytes);
}

void SimulatorSession::writeBytes(const QByteArray &data)
{
    if (m_closing || m_socket == nullptr) {
        return;
    }

    const int segments = qMax(1, m_fault.splitSegments);
    if (segments == 1) {
        m_socket->write(data);
        m_socket->flush();
        return;
    }

    // 拆成 segments 段写入；TCP 可能再合并，但客户端解包逻辑必须能处理。
    const int chunkSize = qMax(1, (data.size() + segments - 1) / segments);
    for (int offset = 0; offset < data.size(); offset += chunkSize) {
        m_socket->write(data.mid(offset, chunkSize));
        m_socket->flush();
    }
}

void SimulatorSession::sendOversizeOnce()
{
    // 手工构造 22 字节报文头：Magic 合法、Header CRC 正确，但长度超过 1 MiB，
    // 客户端在 decodeHeader 阶段就会判定为致命流错误并断开。
    QByteArray header;
    QDataStream out(&header, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::BigEndian);
    out << quint16(0x4453) << quint8(1)
        << quint8(static_cast<quint8>(MessageType::Telemetry)) << quint16(0)
        << quint32(0) << quint32(1024u * 1024u + 1u);
    out << crc32(header) << quint32(0);

    qCWarning(lcSimulator) << "session" << m_id << "fault: send oversize length";
    m_socket->write(header);
    m_socket->flush();
}

void SimulatorSession::sendForcedAlarm(AlarmState state, const QString &text)
{
    const Alarm alarm{9001, 1001, AlarmSeverity::Critical,
                      static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()), state, text};
    const auto payload = encodeAlarm(alarm);
    if (payload.hasValue()) {
        sendFrame(MessageType::Alarm, kFlagNone, 0, payload.value());
    }
}

void SimulatorSession::sendError(quint32 requestId, quint16 code, const QString &text)
{
    // 把错误单独encode编码
    const Result<QByteArray> payload = encodeError(Error{code, text});  // 编码 ERROR 消息体
    if (payload.hasValue()) {  // 编码成功才发
        sendFrame(MessageType::Error, kFlagResponse, requestId, payload.value());  // 以响应标志发错误
    }
}

} // namespace devicescope::simulator