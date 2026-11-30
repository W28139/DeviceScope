#pragma once

#include "core/Logging.h"
#include "network/ConnectionState.h"

#include "devicescope/protocol/Message.h"

#include <QtCore/QHash>
#include <QtCore/QVector>
#include <QtWidgets/QMainWindow>

class QCloseEvent;
class QComboBox;
class QDateTimeEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

namespace devicescope::client {
class HistoryRepository;
class NetworkClient;
class StorageClient;
class TelemetryQueue;
}

// 主窗口：负责 UI 布局与交互，展示连接状态和遥测数据
// 自身不处理底层连接逻辑，通过 NetworkClient / TelemetryQueue 与工作线程交互
class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(const QString &dbPath = QString(), QWidget *parent = nullptr);
    ~MainWindow() override; // 释放历史查询的只读连接

protected:
    void closeEvent(QCloseEvent *event) override; // 退出前刷空并关闭存储线程

private:
    // ---------- 初始化 ----------
    void setupUi();                     // 搭建界面骨架（调用下面的 createXxxTab 等）
    QWidget *createRealtimeTab();       // 创建“实时数据”页，返回页面对应 QWidget
    QWidget *createAlarmTab();          // 创建“报警”页：活动报警 + 报警历史
    QWidget *createHistoryTab();        // 创建“历史”页：时间范围 + 分页 + CSV 导出
    QWidget *createLogTab();            // 创建“日志”页：实时分类日志 + 级别/文本过滤

    // ---------- 交互槽函数 ----------
    void onConnectClicked();            // “连接”按钮：读取 host/port 并请求连接
    void onDisconnectClicked();         // “断开”按钮：请求断开
    void updateForState(devicescope::client::ConnectionState state);  // 根据连接状态刷新按钮可用性、状态标签等

    // ---------- 数据刷新 ----------
    void onTelemetryTick();             // 定时器回调：从 TelemetryQueue 批量取数据并刷新视图
    void appendSamples(const QVector<devicescope::protocol::Telemetry> &samples); // 追加一批样本到表格
    void updateSnapshot(const devicescope::protocol::Telemetry &sample);          // 更新“最新值”面板（温度/压力/RPM 等）
    void clearRealtimeView();           // 清空实时视图（断开或重连时调用）

    // ---------- 控制命令 ----------
    void onCommandClicked(devicescope::protocol::CommandId commandId); // 用户点击控制按钮
    void updateCommandButtons();                                       // 根据连接状态与在途命令刷新按钮
    void onCommandSent(quint32 requestId, devicescope::protocol::CommandId commandId); // 命令已发出
    void onCommandAcknowledged(quint32 requestId, devicescope::protocol::CommandId commandId,
                               devicescope::protocol::AckResult result, const QString &message,
                               qint64 latencyMs);                      // 收到 ACK
    void onCommandTimedOut(quint32 requestId);                         // 命令超时
    void onCommandFailed(quint32 requestId, const QString &reason);    // 命令失败/未发出
    void updateCommandRow(quint32 requestId, const QString &status, const QString &latency,
                          const QString &message);                     // 按 requestId 更新历史行
    void trimCommandRows();                                            // 限制命令历史行数

    // ---------- 报警展示 ----------
    void onAlarmReceived(const devicescope::protocol::Alarm &alarm);   // 处理一条报警事件
    void clearActiveAlarms();                                          // 清空活动报警（断开时）
    void addActiveAlarmRow(const devicescope::protocol::Alarm &alarm); // 活动报警表新增一行
    void removeActiveAlarmRow(quint32 alarmId);                        // 按 alarmId 移除活动行
    void appendAlarmHistoryRow(const devicescope::protocol::Alarm &alarm); // 历史表追加事件

    // ---------- 历史查询 ----------
    void onHistoryQueryClicked();       // 按当前条件从第 1 页开始查询
    void onHistoryPrevClicked();        // 上一页（更新的数据）
    void onHistoryNextClicked();        // 下一页（更早的数据）
    void onHistoryExportClicked();      // 导出当前页为 CSV
    void refreshHistoryPage();          // 按快照范围/页大小/偏移量查询并刷新表格
    void updateHistoryButtons();        // 根据就绪状态、偏移量和 hasMore 刷新按钮

    // ---------- 日志页 ----------
    void onLogEntryAdded(const devicescope::client::LogEntry &entry); // 追加一条日志
    void applyLogFilter();                                            // 按级别/文本隐藏已有行
    void clearLogView();                                              // 只清空表格，不删文件
    bool logEntryMatches(const devicescope::client::LogEntry &entry) const;

    // ---------- 业务对象（非拥有/外部注入） ----------
    devicescope::client::NetworkClient *m_network = nullptr;   // 网络客户端：连接/断开入口
    devicescope::client::TelemetryQueue *m_telemetry = nullptr; // 遥测队列：工作线程写入、UI 线程消费
    devicescope::client::StorageClient *m_storage = nullptr;   // 存储：独立线程中的 SQLite 写入

    // ---------- 连接参数输入 ----------
    QLineEdit *m_hostEdit = nullptr;    // 主机地址输入框
    QSpinBox *m_portSpin = nullptr;     // 端口输入框

    // ---------- 连接控制 ----------
    QPushButton *m_connectButton = nullptr;    // “连接”按钮
    QPushButton *m_disconnectButton = nullptr; // “断开”按钮

    // ---------- 状态显示 ----------
    QLabel *m_stateLabel = nullptr;     // 当前连接状态（Disconnected/Connecting/Connected...）
    QLabel *m_deviceLabel = nullptr;    // 设备信息（型号/ID 等）
    QLabel *m_statsLabel = nullptr;     // 收发统计（累计样本数、速率等）
    QLabel *m_droppedLabel = nullptr;   // 丢弃计数（与 m_shownDropped 配合，只显示增量/当前值）
    QLabel *m_storageLabel = nullptr;   // 存储写入行数与队列丢弃数

    // ---------- 实时数据页控件 ----------
    QTableWidget *m_telemetryTable = nullptr; // 历史/滚动样本表格
    QLabel *m_temperatureLabel = nullptr;     // 最新温度值
    QLabel *m_pressureLabel = nullptr;        // 最新压力值
    QLabel *m_rpmLabel = nullptr;             // 最新转速值
    QLabel *m_stateValueLabel = nullptr;      // 最新设备状态值
    QLabel *m_lastUpdateLabel = nullptr;      // 最近一次更新时间戳

    // ---------- 控制命令控件 ----------
    QPushButton *m_startButton = nullptr;     // 启动按钮
    QPushButton *m_stopButton = nullptr;      // 停止按钮
    QPushButton *m_resetButton = nullptr;     // 复位按钮
    QTableWidget *m_commandTable = nullptr;   // 命令历史表格
    QHash<quint32, int> m_commandRows;        // requestId -> 命令历史行号
    QHash<quint32, devicescope::protocol::CommandId> m_commandIds; // requestId -> 命令类型（用于落盘）
    bool m_commandInFlight = false;           // 是否有命令尚未收到终态（当前是否有一条命令已经发出去了，但还没有收到最终结果）
    devicescope::client::ConnectionState m_currentState
        = devicescope::client::ConnectionState::Disconnected;  // 当前连接状态

    // ---------- 报警控件 ----------
    QTableWidget *m_activeAlarmTable = nullptr;   // 活动报警表
    QTableWidget *m_alarmHistoryTable = nullptr;  // 报警历史表
    QHash<quint32, int> m_activeAlarmRows;        // alarmId -> 活动报警行号(用于删除任意警告行)
    QHash<quint32, devicescope::protocol::AlarmState> m_lastAlarmStates; // 去重：alarmId -> 最近状态

    // ---------- 历史查询页控件 ----------
    devicescope::client::HistoryRepository *m_history = nullptr; // UI 线程只读连接，storageReady 后打开
    QDateTimeEdit *m_historyFromEdit = nullptr;   // 起始时间
    QDateTimeEdit *m_historyToEdit = nullptr;     // 结束时间
    QComboBox *m_historyPageSizeCombo = nullptr;  // 每页 100/1000
    QPushButton *m_historyQueryButton = nullptr;  // 查询（重置到第 1 页）
    QPushButton *m_historyPrevButton = nullptr;   // 上一页
    QPushButton *m_historyNextButton = nullptr;   // 下一页
    QPushButton *m_historyExportButton = nullptr; // 导出当前页 CSV
    QLabel *m_historyCountLabel = nullptr;        // 页码与本页行数
    QTableWidget *m_historyTable = nullptr;       // 查询结果表
    QVector<devicescope::protocol::Telemetry> m_historyRows; // 当前页数据（导出用）
    qint64 m_historyFromMs = 0;    // 查询快照：起始时间（UTC 毫秒）
    qint64 m_historyToMs = 0;      // 查询快照：结束时间（UTC 毫秒）
    int m_historyOffset = 0;       // 当前页偏移量
    int m_historyPageSize = 100;   // 当前页大小
    bool m_historyHasMore = false; // 是否还有下一页
    bool m_historyQueried = false; // 是否已执行过查询（页大小变化时决定是否重查）

    // ---------- 日志页控件 ----------
    QTableWidget *m_logTable = nullptr;         // 实时日志（时间/级别/分类/消息）
    QComboBox *m_logLevelCombo = nullptr;       // 最低级别过滤
    QLineEdit *m_logFilterEdit = nullptr;       // 分类/消息文本过滤
    QPushButton *m_logClearButton = nullptr;    // 清空显示

    // ---------- 刷新节流 ----------
    QTimer *m_refreshTimer = nullptr;   // 周期性刷新 UI（避免每条数据都更新界面）
    quint64 m_shownDropped = 0;         // 上次已展示的丢弃数，用于只在变化时刷新或计算增量
};