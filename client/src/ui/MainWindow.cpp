#include "ui/MainWindow.h"

#include "core/Logging.h"
#include "core/TelemetryQueue.h"
#include "network/NetworkClient.h"
#include "storage/HistoryRepository.h"
#include "storage/StorageClient.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDebug>
#include <QtCore/QFile>
#include <QtCore/QTimer>
#include <QtCore/QVariant>
#include <QtGui/QCloseEvent>
#include <QtGui/QColor>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDateTimeEdit>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QStatusBar>
#include <QtWidgets/QTabWidget>
#include <QtWidgets/QTableWidget>
#include <QtWidgets/QTableWidgetItem>
#include <QtWidgets/QVBoxLayout>
#include <QtWidgets/QWidget>

using devicescope::client::CommandResultCode;
using devicescope::client::ConnectionState;
using devicescope::client::LogEntry;
using devicescope::client::LogHub;
using devicescope::client::LogLevel;
using devicescope::client::HistoryPage;
using devicescope::client::HistoryQuery;
using devicescope::client::HistoryRepository;
using devicescope::client::NetworkClient;
using devicescope::client::StorageClient;
using devicescope::client::lcDb;
using devicescope::client::lcUi;
using devicescope::protocol::AckResult;
using devicescope::protocol::Telemetry;

namespace {

constexpr int kRefreshIntervalMs = 50;   // UI 刷新上限约 20 FPS
constexpr int kMaxDrainPerTick = 200;    // 单次最多取出的样本数，避免卡顿恢复时爆发
constexpr int kMaxRows = 200;            // 表格保留的最近遥测条数
constexpr int kMaxCommandRows = 200;     // 命令历史最多保留的条数
constexpr qint64 kCommandTimeoutMs = 3000; // 与网络层默认命令超时保持一致，仅用于文案
constexpr int kMaxAlarmHistoryRows = 500; // 报警历史最多保留的条数
constexpr int kMaxLogRows = 2000;         // 日志页最多保留的条数

QString logLevelText(LogLevel level)
{
    switch (level) {
    case LogLevel::Debug:
        return QObject::tr("调试");
    case LogLevel::Info:
        return QObject::tr("信息");
    case LogLevel::Warning:
        return QObject::tr("警告");
    case LogLevel::Critical:
        return QObject::tr("严重");
    }
    return QObject::tr("信息");
}

// 把状态字段转为文字，方便显示
QString deviceStateText(devicescope::protocol::DeviceState state)
{
    switch (state) {
    case devicescope::protocol::DeviceState::Idle:
        return QObject::tr("空闲");
    case devicescope::protocol::DeviceState::Running:
        return QObject::tr("运行中");
    case devicescope::protocol::DeviceState::Stopped:
        return QObject::tr("已停止");
    case devicescope::protocol::DeviceState::Fault:
        return QObject::tr("故障");
    }
    return QObject::tr("未知");
}

// 格式化时间
QString formatTimestamp(quint64 timestampMs)
{
    return QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(timestampMs))
        .toString(QStringLiteral("HH:mm:ss.zzz"));
}

// 历史查询需要完整日期，避免跨天数据无法区分
QString formatHistoryTimestamp(quint64 timestampMs)
{
    return QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(timestampMs))
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

// 命令名称
QString commandText(devicescope::protocol::CommandId commandId)
{
    switch (commandId) {
    case devicescope::protocol::CommandId::Start:
        return QObject::tr("启动");
    case devicescope::protocol::CommandId::Stop:
        return QObject::tr("停止");
    case devicescope::protocol::CommandId::Reset:
        return QObject::tr("复位");
    }
    return QObject::tr("未知");
}

// ACK 结果名称
QString ackResultText(devicescope::protocol::AckResult result)
{
    switch (result) {
    case devicescope::protocol::AckResult::Ok:
        return QObject::tr("成功");
    case devicescope::protocol::AckResult::Rejected:
        return QObject::tr("被拒绝");
    case devicescope::protocol::AckResult::Failed:
        return QObject::tr("失败");
    }
    return QObject::tr("未知");
}

// 协议 ACK 结果映射为落盘使用的终态编码。
CommandResultCode commandResultCode(AckResult result)
{
    switch (result) {
    case AckResult::Ok:
        return CommandResultCode::Ok;
    case AckResult::Rejected:
        return CommandResultCode::Rejected;
    case AckResult::Failed:
        return CommandResultCode::Failed;
    }
    return CommandResultCode::Failed;
}

// 报警等级名称
QString severityText(devicescope::protocol::AlarmSeverity severity)
{
    switch (severity) {
    case devicescope::protocol::AlarmSeverity::Info:
        return QObject::tr("提示");
    case devicescope::protocol::AlarmSeverity::Warning:
        return QObject::tr("警告");
    case devicescope::protocol::AlarmSeverity::Critical:
        return QObject::tr("严重");
    }
    return QObject::tr("未知");
}

// 报警等级颜色：在白色背景上保持足够对比度
QColor severityColor(devicescope::protocol::AlarmSeverity severity)
{
    switch (severity) {
    case devicescope::protocol::AlarmSeverity::Info:
        return QColor(0x15, 0x65, 0xC0);   // 蓝色
    case devicescope::protocol::AlarmSeverity::Warning:
        return QColor(0xB2, 0x6A, 0x00);   // 琥珀色
    case devicescope::protocol::AlarmSeverity::Critical:
        return QColor(0xC6, 0x28, 0x28);   // 红色
    }
    return QColor(Qt::black);
}

// 报警事件状态名称
QString alarmStateText(devicescope::protocol::AlarmState state)
{
    return state == devicescope::protocol::AlarmState::Raised ? QObject::tr("产生")
                                                              : QObject::tr("清除");
}

} // namespace

MainWindow::MainWindow(const QString &dbPath, QWidget *parent)
    : QMainWindow(parent)
    , m_network(new NetworkClient(this))
    , m_telemetry(m_network->telemetryQueue())
    , m_storage(new StorageClient(dbPath, m_network->storageTelemetryQueue(), this))
{
    setWindowTitle(QStringLiteral("DeviceScope %1")
                       .arg(QCoreApplication::applicationVersion()));
    setMinimumSize(800, 500);
    resize(960, 640);

    setupUi();

    connect(m_network, &NetworkClient::connectionStateChanged, this, &MainWindow::updateForState);
    connect(m_network, &NetworkClient::handshakeSucceeded, this,
            [this](quint16 deviceId, const QString &deviceName) {
                m_deviceLabel->setText(
                    tr("设备: %1 (#%2)").arg(deviceName).arg(deviceId));
                m_storage->setDeviceId(deviceId);
            });
    connect(m_network, &NetworkClient::connectionError, this,
            [this](const QString &message) {
                // 保留错误文本，直到下一次连接或断开
                statusBar()->showMessage(message);
            });
    connect(m_network, &NetworkClient::reconnectScheduled, this,
            [this](int attempt, int delayMs) {
                statusBar()->showMessage(
                    tr("连接断开，第 %1 次重连将在 %2 秒后开始")
                        .arg(attempt)
                        .arg(delayMs / 1000.0, 0, 'f', 1));
            });
    connect(m_network, &NetworkClient::commandSent, this, &MainWindow::onCommandSent);
    connect(m_network, &NetworkClient::commandAcknowledged, this,
            &MainWindow::onCommandAcknowledged);
    connect(m_network, &NetworkClient::commandTimedOut, this,
            &MainWindow::onCommandTimedOut);
    connect(m_network, &NetworkClient::commandFailed, this, &MainWindow::onCommandFailed);
    connect(m_network, &NetworkClient::statsChanged, this,
            [this](quint64 receivedFrames) {
                m_statsLabel->setText(tr("收包: %1").arg(receivedFrames));
            });
    connect(m_network, &NetworkClient::alarmReceived, this,
            &MainWindow::onAlarmReceived);

    // 定时批量取遥测：网络线程只负责入队，UI 线程每 50 ms 刷新一次。
    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(kRefreshIntervalMs);
    connect(m_refreshTimer, &QTimer::timeout, this, &MainWindow::onTelemetryTick);
    m_refreshTimer->start();

    // 存储线程报告“数据库已就绪”后，在 UI 线程为历史查询单独开一个只读连接
    connect(m_storage, &StorageClient::storageReady, this,
            [this](const QString &path) {
                qCInfo(lcDb) << "storage ready:" << path;

                // 历史查询使用 UI 线程的独立只读连接；失败只禁用历史页。
                auto *history = new HistoryRepository(path);
                QString error;
                if (!history->open(&error)) {
                    qCWarning(lcDb) << "history open failed:" << error;
                    statusBar()->showMessage(tr("历史查询不可用: %1").arg(error), 5000);
                    delete history;
                    return; // 不设置 m_history，历史按钮保持禁用
                }
                m_history = history;
                updateHistoryButtons();
            });
    connect(m_storage, &StorageClient::storageError, this,
            [this](const QString &message) {
                qCWarning(lcDb) << "storage error:" << message;
                statusBar()->showMessage(message);
            });
    connect(m_storage, &StorageClient::statsChanged, this,
            [this](quint64 writtenRows, quint64 droppedRows) {
                m_storageLabel->setText(tr("存储: 写入 %1 / 丢弃 %2")
                                            .arg(writtenRows)
                                            .arg(droppedRows));
            });

    updateForState(ConnectionState::Disconnected);
}

MainWindow::~MainWindow()
{
    delete m_history;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_refreshTimer != nullptr) {
        m_refreshTimer->stop();
    }
    // 先释放读连接，再让存储线程关闭写连接。
    delete m_history;
    m_history = nullptr;
    m_network->disconnectFromHost();
    if (m_storage != nullptr) {
        m_storage->shutdown();
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::setupUi()
{
    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);

    // 顶部连接栏
    auto *connectionBar = new QWidget(central);
    auto *barLayout = new QHBoxLayout(connectionBar);
    barLayout->setContentsMargins(0, 0, 0, 0);

    barLayout->addWidget(new QLabel(tr("地址"), connectionBar));
    m_hostEdit = new QLineEdit(QStringLiteral("127.0.0.1"), connectionBar);
    m_hostEdit->setMaximumWidth(160);
    barLayout->addWidget(m_hostEdit);

    barLayout->addWidget(new QLabel(tr("端口"), connectionBar));
    m_portSpin = new QSpinBox(connectionBar);
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(9000);
    barLayout->addWidget(m_portSpin);

    m_connectButton = new QPushButton(tr("连接"), connectionBar);
    m_disconnectButton = new QPushButton(tr("断开"), connectionBar);
    m_disconnectButton->setEnabled(false);
    barLayout->addWidget(m_connectButton);
    barLayout->addWidget(m_disconnectButton);
    barLayout->addStretch(1);

    m_stateLabel = new QLabel(connectionBar);
    barLayout->addWidget(m_stateLabel);
    layout->addWidget(connectionBar);

    // 中部标签页：实时监控、报警、历史、日志
    auto *tabs = new QTabWidget(central);
    tabs->addTab(createRealtimeTab(), tr("实时监控"));
    tabs->addTab(createAlarmTab(), tr("报警"));
    tabs->addTab(createHistoryTab(), tr("历史"));
    tabs->addTab(createLogTab(), tr("日志"));
    layout->addWidget(tabs, 1);

    setCentralWidget(central);

    // 底部状态栏
    m_deviceLabel = new QLabel(tr("设备: -"), this);
    m_statsLabel = new QLabel(tr("收包: 0"), this);
    m_droppedLabel = new QLabel(tr("丢弃样本: 0"), this);
    m_storageLabel = new QLabel(tr("存储: 写入 0 / 丢弃 0"), this);
    statusBar()->addPermanentWidget(m_deviceLabel);
    statusBar()->addPermanentWidget(m_statsLabel);
    statusBar()->addPermanentWidget(m_droppedLabel);
    statusBar()->addPermanentWidget(m_storageLabel);

    connect(m_connectButton, &QPushButton::clicked, this, &MainWindow::onConnectClicked);
    connect(m_disconnectButton, &QPushButton::clicked, this,
            &MainWindow::onDisconnectClicked);
}

QWidget *MainWindow::createRealtimeTab()
{
    auto *tab = new QWidget;   // “实时数据”页的根容器

    // ---------- 当前值快照区 ----------
    // 只展示最新一条样本，避免逐样本刷新整个表格；每 tick 只更新这几个 label
    auto *snapshotBox = new QGroupBox(tr("当前值"), tab);
    auto *form = new QFormLayout(snapshotBox);           // 表单布局：左标签右值
    m_temperatureLabel = new QLabel(QStringLiteral("-"), snapshotBox);  // 初始占位符 "-"
    m_pressureLabel = new QLabel(QStringLiteral("-"), snapshotBox);
    m_rpmLabel = new QLabel(QStringLiteral("-"), snapshotBox);
    m_stateValueLabel = new QLabel(QStringLiteral("-"), snapshotBox);
    m_lastUpdateLabel = new QLabel(QStringLiteral("-"), snapshotBox);
    form->addRow(tr("温度"), m_temperatureLabel);
    form->addRow(tr("压力"), m_pressureLabel);
    form->addRow(tr("转速"), m_rpmLabel);
    form->addRow(tr("设备状态"), m_stateValueLabel);
    form->addRow(tr("最后更新"), m_lastUpdateLabel);

    // ---------- 设备控制 ----------
    // 三个按钮与当前值面板并排，未连接或有命令在途时禁用
    auto *controlBox = new QGroupBox(tr("设备控制"), tab);
    auto *controlLayout = new QHBoxLayout(controlBox);
    m_startButton = new QPushButton(tr("启动"), controlBox);
    m_stopButton = new QPushButton(tr("停止"), controlBox);
    m_resetButton = new QPushButton(tr("复位"), controlBox);
    controlLayout->addWidget(m_startButton);
    controlLayout->addWidget(m_stopButton);
    controlLayout->addWidget(m_resetButton);
    controlLayout->addStretch(1);

    connect(m_startButton, &QPushButton::clicked, this,
            [this] { onCommandClicked(devicescope::protocol::CommandId::Start); });
    connect(m_stopButton, &QPushButton::clicked, this,
            [this] { onCommandClicked(devicescope::protocol::CommandId::Stop); });
    connect(m_resetButton, &QPushButton::clicked, this,
            [this] { onCommandClicked(devicescope::protocol::CommandId::Reset); });
    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(false);
    m_resetButton->setEnabled(false);

    // ---------- 最近遥测表格 ----------
    // 0 行 5 列；行数由 kMaxRows 在 appendSamples 中限制（滚动窗口）
    m_telemetryTable = new QTableWidget(0, 5, tab);
    m_telemetryTable->setHorizontalHeaderLabels(
        {tr("时间"), tr("温度 (°C)"), tr("压力 (kPa)"), tr("转速 (rpm)"), tr("状态")});
    m_telemetryTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);  // 列宽平均撑满
    m_telemetryTable->horizontalHeader()->setHighlightSections(false);  // 点击表头不高亮
    m_telemetryTable->verticalHeader()->setVisible(false);              // 隐藏行号列
    m_telemetryTable->setEditTriggers(QAbstractItemView::NoEditTriggers); // 只读，禁止编辑
    m_telemetryTable->setSelectionBehavior(QAbstractItemView::SelectRows); // 选中整行
    m_telemetryTable->setSelectionMode(QAbstractItemView::SingleSelection); // 单选
    m_telemetryTable->setAlternatingRowColors(true);   // 隔行变色，易读
    m_telemetryTable->setShowGrid(false);              // 隐藏网格线，观感更干净

    // ---------- 命令历史 ----------
    // 时间为发送时刻，状态/延迟/信息由 requestId 对应的信号回填
    auto *historyLabel = new QLabel(tr("命令历史"), tab);
    m_commandTable = new QTableWidget(0, 6, tab);
    m_commandTable->setHorizontalHeaderLabels(
        {tr("时间"), tr("命令"), tr("ID"), tr("状态"), tr("延迟"), tr("信息")});
    auto *commandHeader = m_commandTable->horizontalHeader();
    for (int column = 0; column < 5; ++column) {
        commandHeader->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    }
    commandHeader->setSectionResizeMode(5, QHeaderView::Stretch);  // 信息列占满剩余宽度
    commandHeader->setHighlightSections(false);
    m_commandTable->verticalHeader()->setVisible(false);
    m_commandTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_commandTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_commandTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_commandTable->setAlternatingRowColors(true);
    m_commandTable->setShowGrid(false);

    // ---------- 页面整体布局 ----------
    // 顶部：当前值 + 设备控制并排；中部遥测表格；底部命令历史
    auto *topRow = new QHBoxLayout;
    topRow->addWidget(snapshotBox, 1);
    topRow->addWidget(controlBox);

    auto *layout = new QVBoxLayout(tab);
    layout->addLayout(topRow);
    layout->addWidget(m_telemetryTable, 3);
    layout->addWidget(historyLabel);
    layout->addWidget(m_commandTable, 2);
    return tab;
}

QWidget *MainWindow::createAlarmTab()
{
    auto *tab = new QWidget;

    // ---------- 活动报警 ----------
    auto *activeLabel = new QLabel(tr("活动报警"), tab);
    m_activeAlarmTable = new QTableWidget(0, 4, tab);
    m_activeAlarmTable->setHorizontalHeaderLabels(
        {tr("时间"), tr("代码"), tr("等级"), tr("消息")});

    // ---------- 报警历史 ----------
    auto *historyLabel = new QLabel(tr("报警历史"), tab);
    m_alarmHistoryTable = new QTableWidget(0, 5, tab);
    m_alarmHistoryTable->setHorizontalHeaderLabels(
        {tr("时间"), tr("代码"), tr("等级"), tr("消息"), tr("状态")});

    for (QTableWidget *table : {m_activeAlarmTable, m_alarmHistoryTable}) {
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->horizontalHeader()->setHighlightSections(false);
        table->verticalHeader()->setVisible(false);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setAlternatingRowColors(true);
        table->setShowGrid(false);
    }
    // 消息列占满剩余空间，其余列按内容压缩
    auto *activeHeader = m_activeAlarmTable->horizontalHeader();
    for (int column : {0, 1, 2}) {
        activeHeader->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    }
    activeHeader->setSectionResizeMode(3, QHeaderView::Stretch);

    auto *historyHeader = m_alarmHistoryTable->horizontalHeader();
    for (int column : {0, 1, 2, 4}) {
        historyHeader->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    }
    historyHeader->setSectionResizeMode(3, QHeaderView::Stretch);

    auto *layout = new QVBoxLayout(tab);
    layout->addWidget(activeLabel);
    layout->addWidget(m_activeAlarmTable, 1);
    layout->addWidget(historyLabel);
    layout->addWidget(m_alarmHistoryTable, 2);
    return tab;
}

// =====================================================================
// 创建"历史数据"标签页：查询条件区 + 结果表格 + 分页/导出
// =====================================================================
QWidget *MainWindow::createHistoryTab()
{
    auto *tab = new QWidget;

    // ---------- 查询条件区 ----------
    // 起始时间：默认 7 天前，精确到秒，带日历弹窗
    m_historyFromEdit = new QDateTimeEdit(tab);
    m_historyFromEdit->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    m_historyFromEdit->setCalendarPopup(true);
    m_historyFromEdit->setDateTime(QDateTime::currentDateTime().addDays(-7));

    // 结束时间：默认当前时间
    m_historyToEdit = new QDateTimeEdit(tab);
    m_historyToEdit->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    m_historyToEdit->setCalendarPopup(true);
    m_historyToEdit->setDateTime(QDateTime::currentDateTime());

    // 每页条数选择（100 / 1000，data 里存实际值）
    m_historyPageSizeCombo = new QComboBox(tab);
    m_historyPageSizeCombo->addItem(tr("每页 100"), 100);
    m_historyPageSizeCombo->addItem(tr("每页 1000"), 1000);

    // 操作按钮与状态标签
    m_historyQueryButton = new QPushButton(tr("查询"), tab);
    m_historyPrevButton = new QPushButton(tr("上一页"), tab);
    m_historyNextButton = new QPushButton(tr("下一页"), tab);
    m_historyExportButton = new QPushButton(tr("导出当前页 CSV"), tab);
    m_historyCountLabel = new QLabel(tr("本页 0 行"), tab);

    // 数据库就绪前禁用所有操作（由 updateHistoryButtons() 后续接管）
    m_historyQueryButton->setEnabled(false);
    m_historyPrevButton->setEnabled(false);
    m_historyNextButton->setEnabled(false);
    m_historyExportButton->setEnabled(false);

    // 查询条件一行水平布局
    auto *controls = new QHBoxLayout;
    controls->addWidget(new QLabel(tr("起始"), tab));
    controls->addWidget(m_historyFromEdit);
    controls->addWidget(new QLabel(tr("结束"), tab));
    controls->addWidget(m_historyToEdit);
    controls->addWidget(m_historyPageSizeCombo);
    controls->addWidget(m_historyQueryButton);
    controls->addWidget(m_historyPrevButton);
    controls->addWidget(m_historyNextButton);
    controls->addWidget(m_historyExportButton);
    controls->addStretch(1);              // 弹簧把计数标签推到最右
    controls->addWidget(m_historyCountLabel);

    // ---------- 查询结果表格 ----------
    m_historyTable = new QTableWidget(0, 5, tab);
    m_historyTable->setHorizontalHeaderLabels(
        {tr("时间"), tr("温度 (°C)"), tr("压力 (kPa)"), tr("转速 (rpm)"), tr("状态")});
    m_historyTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_historyTable->horizontalHeader()->setHighlightSections(false);
    // 时间列按内容宽度，其余列均分
    m_historyTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_historyTable->verticalHeader()->setVisible(false);
    m_historyTable->setEditTriggers(QAbstractItemView::NoEditTriggers);      // 只读
    m_historyTable->setSelectionBehavior(QAbstractItemView::SelectRows);     // 整行选中
    m_historyTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_historyTable->setAlternatingRowColors(true);                           // 斑马纹
    m_historyTable->setShowGrid(false);                                      // 隐藏网格线

    auto *layout = new QVBoxLayout(tab);
    layout->addLayout(controls);
    layout->addWidget(m_historyTable, 1);   // 表格占据剩余空间

    // ---------- 信号连接 ----------
    connect(m_historyQueryButton, &QPushButton::clicked, this,
            &MainWindow::onHistoryQueryClicked);
    connect(m_historyPrevButton, &QPushButton::clicked, this,
            &MainWindow::onHistoryPrevClicked);
    connect(m_historyNextButton, &QPushButton::clicked, this,
            &MainWindow::onHistoryNextClicked);
    connect(m_historyExportButton, &QPushButton::clicked, this,
            &MainWindow::onHistoryExportClicked);
    // 换页大小：仅在已有查询结果时，从第 1 页重新查询
    connect(m_historyPageSizeCombo, &QComboBox::currentIndexChanged, this, [this] {
        if (!m_historyQueried) {
            return;
        }
        m_historyPageSize = m_historyPageSizeCombo->currentData().toInt();
        m_historyOffset = 0;
        refreshHistoryPage();
    });

    return tab;
}

// 日志页：展示 LogHub 实时推送的 app.* 日志，支持级别与文本过滤。
QWidget *MainWindow::createLogTab()
{
    auto *tab = new QWidget;

    // ---------- 过滤栏 ----------
    auto *controls = new QHBoxLayout;
    controls->addWidget(new QLabel(tr("级别"), tab));

    m_logLevelCombo = new QComboBox(tab);
    m_logLevelCombo->addItem(tr("全部"), -1);
    m_logLevelCombo->addItem(tr("调试"), static_cast<int>(LogLevel::Debug));
    m_logLevelCombo->addItem(tr("信息"), static_cast<int>(LogLevel::Info));
    m_logLevelCombo->addItem(tr("警告"), static_cast<int>(LogLevel::Warning));
    m_logLevelCombo->addItem(tr("严重"), static_cast<int>(LogLevel::Critical));
    m_logLevelCombo->setCurrentIndex(m_logLevelCombo->findData(static_cast<int>(LogLevel::Info)));
    controls->addWidget(m_logLevelCombo);

    m_logFilterEdit = new QLineEdit(tab);
    m_logFilterEdit->setPlaceholderText(tr("按分类或消息过滤"));
    controls->addWidget(m_logFilterEdit, 1);

    m_logClearButton = new QPushButton(tr("清空"), tab);
    controls->addWidget(m_logClearButton);

    // ---------- 日志表格 ----------
    m_logTable = new QTableWidget(0, 4, tab);
    m_logTable->setHorizontalHeaderLabels(
        {tr("时间"), tr("级别"), tr("分类"), tr("消息")});
    m_logTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_logTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_logTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_logTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_logTable->horizontalHeader()->setHighlightSections(false);
    m_logTable->verticalHeader()->setVisible(false);
    m_logTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_logTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_logTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_logTable->setAlternatingRowColors(true);
    m_logTable->setShowGrid(false);

    auto *layout = new QVBoxLayout(tab);
    layout->addLayout(controls);
    layout->addWidget(m_logTable, 1);

    // ---------- 信号连接 ----------
    // 过滤变化时重新遍历已有行，历史日志也能立即隐藏/显示。
    connect(m_logLevelCombo, &QComboBox::currentIndexChanged, this,
            &MainWindow::applyLogFilter);
    connect(m_logFilterEdit, &QLineEdit::textChanged, this, &MainWindow::applyLogFilter);
    connect(m_logClearButton, &QPushButton::clicked, this, &MainWindow::clearLogView);
    connect(LogHub::instance(), &LogHub::entryAdded, this, &MainWindow::onLogEntryAdded);

    return tab;
}

void MainWindow::onLogEntryAdded(const LogEntry &entry)
{
    if (m_logTable == nullptr) {
        return;
    }
    // 超过上限先删最旧一行，保证表格不会无限增长
    if (m_logTable->rowCount() >= kMaxLogRows) {
        m_logTable->removeRow(0);
    }

    // 在末尾插入新行，写入 时间/级别/分类/消息 四列
    const int row = m_logTable->rowCount();
    m_logTable->insertRow(row);
    m_logTable->setItem(row, 0, new QTableWidgetItem(entry.time));

    auto *levelItem = new QTableWidgetItem(logLevelText(entry.level));
    levelItem->setData(Qt::UserRole, static_cast<int>(entry.level)); // 存原始级别，供过滤时读回
    m_logTable->setItem(row, 1, levelItem);

    m_logTable->setItem(row, 2, new QTableWidgetItem(entry.category));
    m_logTable->setItem(row, 3, new QTableWidgetItem(entry.message));

    // 按当前过滤条件决定该行是否显示；显示时自动滚到底部
    const bool visible = logEntryMatches(entry);
    m_logTable->setRowHidden(row, !visible);
    if (visible) {
        m_logTable->scrollToBottom();
    }
}

bool MainWindow::logEntryMatches(const LogEntry &entry) const
{
    // 级别过滤：低于所选最小级别的隐藏
    const int minLevel = m_logLevelCombo->currentData().toInt();
    if (minLevel >= 0 && static_cast<int>(entry.level) < minLevel) {
        return false;
    }

    // 关键字过滤：空则全部通过，否则分类或消息包含即匹配（忽略大小写）
    const QString text = m_logFilterEdit->text().trimmed();
    if (text.isEmpty()) {
        return true;
    }
    return entry.category.contains(text, Qt::CaseInsensitive)
        || entry.message.contains(text, Qt::CaseInsensitive);
}

void MainWindow::applyLogFilter()
{
    if (m_logTable == nullptr) {
        return;
    }
    // 遍历已有行，从表格里还原 LogEntry，重新计算可见性
    for (int row = 0; row < m_logTable->rowCount(); ++row) {
        LogEntry entry;
        entry.level = static_cast<LogLevel>(
            m_logTable->item(row, 1)->data(Qt::UserRole).toInt());
        entry.category = m_logTable->item(row, 2)->text();
        entry.message = m_logTable->item(row, 3)->text();
        m_logTable->setRowHidden(row, !logEntryMatches(entry));
    }
}

void MainWindow::clearLogView()
{
    // 清空所有行
    if (m_logTable != nullptr) {
        m_logTable->setRowCount(0);
    }
}

// 点击"查询"：取时间区间快照 → 重置分页 → 刷新第一页
void MainWindow::onHistoryQueryClicked()
{
    if (m_history == nullptr) {
        return;
    }

    const qint64 fromMs = m_historyFromEdit->dateTime().toMSecsSinceEpoch();
    // 结束时间精确到秒，+999ms 以包含选中那一整秒
    const qint64 toMs = m_historyToEdit->dateTime().toMSecsSinceEpoch() + 999;
    if (fromMs > toMs) {
        statusBar()->showMessage(tr("起始时间不能晚于结束时间"), 3000);
        return;
    }

    // 保存查询条件快照：后续翻页/导出都基于此，
    // 避免查询期间新写入的数据导致分页漂移
    m_historyFromMs = fromMs;
    m_historyToMs = toMs;
    m_historyPageSize = m_historyPageSizeCombo->currentData().toInt();
    m_historyOffset = 0;
    m_historyQueried = true;
    refreshHistoryPage();
}

// 上一页：偏移量回退一页，不小于 0
void MainWindow::onHistoryPrevClicked()
{
    m_historyOffset = qMax(0, m_historyOffset - m_historyPageSize);
    refreshHistoryPage();
}

// 下一页：偏移量前进一页（是否越界由 hasMore 控制按钮）
void MainWindow::onHistoryNextClicked()
{
    m_historyOffset += m_historyPageSize;
    refreshHistoryPage();
}

// 按当前快照（时间区间/页大小/偏移）查询并刷新表格
void MainWindow::refreshHistoryPage()
{
    if (m_history == nullptr || m_historyTable == nullptr) {
        return;
    }

    HistoryQuery request;
    request.fromMs = m_historyFromMs;
    request.toMs = m_historyToMs;
    request.limit = m_historyPageSize;
    request.offset = m_historyOffset;

    const HistoryPage page = m_history->query(request);
    m_historyRows = page.rows;          // 缓存当前页，供导出使用
    m_historyHasMore = page.hasMore;    // 是否还有下一页

    // 批量填充表格时先关闭刷新，减少重绘抖动
    m_historyTable->setUpdatesEnabled(false);
    m_historyTable->setRowCount(0);
    for (const Telemetry &sample : page.rows) {
        const int row = m_historyTable->rowCount();
        m_historyTable->insertRow(row);
        const auto setItem = [this, row](int column, const QString &text) {
            m_historyTable->setItem(row, column, new QTableWidgetItem(text));
        };
        setItem(0, formatHistoryTimestamp(sample.timestampMs));
        setItem(1, QString::number(sample.temperatureC, 'f', 1));
        setItem(2, QString::number(sample.pressureKPa, 'f', 1));
        setItem(3, QString::number(sample.rpm, 'f', 0));
        setItem(4, deviceStateText(sample.deviceState));
    }
    m_historyTable->setUpdatesEnabled(true);
    m_historyTable->scrollToTop();

    // 更新状态栏与计数标签
    if (!page.ok()) {
        m_historyCountLabel->setText(tr("查询失败"));
        statusBar()->showMessage(page.error, 5000);
    } 
    else {
        const int pageNumber = m_historyOffset / m_historyPageSize + 1;
        m_historyCountLabel->setText(tr("第 %1 页 · 本页 %2 行%3")
                                         .arg(pageNumber)
                                         .arg(page.rows.size())
                                         .arg(page.hasMore ? tr("（还有更多）") : QString()));
    }
    updateHistoryButtons();
}

// 根据当前状态刷新按钮可用性（数据库是否就绪、是否有上/下页、是否有数据可导出）
void MainWindow::updateHistoryButtons()
{
    const bool ready = (m_history != nullptr);
    m_historyQueryButton->setEnabled(ready);
    m_historyPrevButton->setEnabled(ready && m_historyOffset > 0);
    m_historyNextButton->setEnabled(ready && m_historyHasMore);
    m_historyExportButton->setEnabled(ready && !m_historyRows.isEmpty());
}

// 导出当前页为 CSV 文件
void MainWindow::onHistoryExportClicked()
{
    if (m_historyRows.isEmpty()) {
        return;
    }

    // 默认文件名：telemetry-<时间戳>.csv
    const QString suggested = QStringLiteral("telemetry-%1.csv")
                                  .arg(QDateTime::currentDateTime().toString(
                                      QStringLiteral("yyyyMMdd-HHmmss")));
    QString path = QFileDialog::getSaveFileName(this, tr("导出当前页 CSV"), suggested,
                                                tr("CSV 文件 (*.csv)"));
    if (path.isEmpty()) {
        return;   // 用户取消
    }
    // 补全 .csv 后缀
    if (!path.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive)) {
        path += QStringLiteral(".csv");
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        statusBar()->showMessage(tr("导出失败: %1").arg(file.errorString()), 5000);
        return;
    }
    // 复用 HistoryRepository::toCsv 完成转义与拼接
    const QByteArray csv = HistoryRepository::toCsv(m_historyRows);
    if (file.write(csv) != csv.size()) {           // 校验写入完整性
        statusBar()->showMessage(tr("导出失败: %1").arg(file.errorString()), 5000);
        return;
    }
    file.close();
    statusBar()->showMessage(tr("已导出 %1 行到 %2").arg(m_historyRows.size()).arg(path),
                             5000);
}

void MainWindow::onConnectClicked()
{
    const QString host = m_hostEdit->text().trimmed();
    if (host.isEmpty()) {
        statusBar()->showMessage(tr("请输入地址"), 3000);
        return;
    }
    m_network->connectToHost(host, static_cast<quint16>(m_portSpin->value()));
}

void MainWindow::onDisconnectClicked()
{
    m_network->disconnectFromHost();
}

void MainWindow::onTelemetryTick()
{
    if (m_telemetry == nullptr) {
        return;
    }

    const auto samples = m_telemetry->drain(kMaxDrainPerTick);
    if (!samples.isEmpty()) {
        appendSamples(samples);
        updateSnapshot(samples.last());
    }

    // 获取程序丢弃样本总数，只在变化时刷新，避免每帧无意义重绘
    const quint64 dropped = m_telemetry->droppedCount();
    if (m_droppedLabel != nullptr && dropped != m_shownDropped) {
        m_shownDropped = dropped;
        m_droppedLabel->setText(tr("丢弃样本: %1").arg(dropped));
    }
}

void MainWindow::appendSamples(const QVector<Telemetry> &samples)
{
    // 空指针或空批次直接返回，避免无意义操作
    if (m_telemetryTable == nullptr || samples.isEmpty()) {
        return;
    }

    // 批量插入期间关闭重绘，避免每加一行都触发一次界面刷新（性能关键）
    m_telemetryTable->setUpdatesEnabled(false);
    for (const Telemetry &sample : samples) {
        // 追加到表格末尾
        const int row = m_telemetryTable->rowCount();
        m_telemetryTable->insertRow(row);

        // 小工具函数：在第 row 行的 column 列放置文本
        const auto setItem = [this, row](int column, const QString &text) {
            m_telemetryTable->setItem(row, column, new QTableWidgetItem(text));
        };
        // 各列格式化：时间戳 / 温度(1位小数) / 压力(1位小数) / 转速(取整) / 设备状态文本
        setItem(0, formatTimestamp(sample.timestampMs));
        setItem(1, QString::number(sample.temperatureC, 'f', 1));
        setItem(2, QString::number(sample.pressureKPa, 'f', 1));
        setItem(3, QString::number(sample.rpm, 'f', 0));
        setItem(4, deviceStateText(sample.deviceState));
    }

    // 超出最大行数时从顶部逐行删除，保持表格只保留最近 kMaxRows 条（滚动窗口）
    while (m_telemetryTable->rowCount() > kMaxRows) {
        m_telemetryTable->removeRow(0);
    }

    // 恢复重绘并滚到最新一行，让用户始终看到最新数据
    m_telemetryTable->setUpdatesEnabled(true);
    m_telemetryTable->scrollToBottom();
}

void MainWindow::updateSnapshot(const Telemetry &sample)
{
    if (m_temperatureLabel == nullptr) {
        return;
    }

    m_temperatureLabel->setText(QStringLiteral("%1 °C").arg(sample.temperatureC, 0, 'f', 1));
    m_pressureLabel->setText(QStringLiteral("%1 kPa").arg(sample.pressureKPa, 0, 'f', 1));
    m_rpmLabel->setText(QStringLiteral("%1 rpm").arg(sample.rpm, 0, 'f', 0));
    m_stateValueLabel->setText(deviceStateText(sample.deviceState));
    m_lastUpdateLabel->setText(formatTimestamp(sample.timestampMs));
}

void MainWindow::clearRealtimeView()
{
    if (m_telemetryTable != nullptr) {
        m_telemetryTable->setRowCount(0);
    }
    if (m_temperatureLabel != nullptr) {
        m_temperatureLabel->setText(QStringLiteral("-"));
        m_pressureLabel->setText(QStringLiteral("-"));
        m_rpmLabel->setText(QStringLiteral("-"));
        m_stateValueLabel->setText(QStringLiteral("-"));
        m_lastUpdateLabel->setText(QStringLiteral("-"));
    }
}

void MainWindow::updateForState(devicescope::client::ConnectionState state)
{
    m_currentState = state;
    if (state != ConnectionState::Connected) {
        m_commandInFlight = false;  // 非连接态不可能再有命令在途
        clearActiveAlarms();        // 报警属于会话状态，断开即失效；历史保留
    }

    switch (state) {
    case ConnectionState::Disconnected:
        statusBar()->clearMessage();
        m_stateLabel->setText(tr("未连接"));
        m_connectButton->setEnabled(true);
        m_disconnectButton->setEnabled(false);
        m_hostEdit->setEnabled(true);
        m_portSpin->setEnabled(true);
        m_deviceLabel->setText(tr("设备: -"));
        clearRealtimeView();
        break;

    case ConnectionState::Connecting:
        statusBar()->clearMessage();
        m_stateLabel->setText(tr("连接中…"));
        m_connectButton->setEnabled(false);
        m_disconnectButton->setEnabled(true);
        m_hostEdit->setEnabled(false);
        m_portSpin->setEnabled(false);
        clearRealtimeView();  // 重连时清掉旧会话的展示数据
        break;

    case ConnectionState::Handshaking:
        m_stateLabel->setText(tr("握手中…"));
        m_connectButton->setEnabled(false);
        m_disconnectButton->setEnabled(true);
        break;

    case ConnectionState::Connected:
        statusBar()->clearMessage();
        m_stateLabel->setText(tr("已连接"));
        m_connectButton->setEnabled(false);
        m_disconnectButton->setEnabled(true);
        break;

    case ConnectionState::Disconnecting:
        statusBar()->clearMessage();
        m_stateLabel->setText(tr("断开中…"));
        m_connectButton->setEnabled(false);
        m_disconnectButton->setEnabled(false);
        break;

    case ConnectionState::Error:
        m_stateLabel->setText(tr("连接失败"));
        m_connectButton->setEnabled(true);
        m_disconnectButton->setEnabled(false);
        m_hostEdit->setEnabled(true);
        m_portSpin->setEnabled(true);
        m_deviceLabel->setText(tr("设备: -"));
        clearRealtimeView();
        break;
    }

    updateCommandButtons();
}

// 命令按钮点击处理：检查状态 -> 必要时确认 -> 置在途 -> 发送
void MainWindow::onCommandClicked(devicescope::protocol::CommandId commandId)
{
    // 已有命令在途，或未连接，直接忽略(避免重复向终端发送命令)
    if (m_commandInFlight || m_currentState != ConnectionState::Connected) {
        return;
    }

    // 停止/复位属于破坏性操作，需要用户确认；启动不确认。
    if (commandId != devicescope::protocol::CommandId::Start) {
        const auto answer = QMessageBox::question(
            this, tr("确认命令"),
            tr("确定要%1设备吗？").arg(commandText(commandId)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            return;
        }
    }

    // 点击即置在途，堵住 commandSent 返回前的双击窗口。
    m_commandInFlight = true;
    updateCommandButtons();
    // 发送命令
    m_network->sendCommand(commandId);
}

// 根据“已连接 + 无在途命令”统一刷新三个命令按钮的可用状态
void MainWindow::updateCommandButtons()
{
    // 如果是已连接且无命令在途中，那三个按钮就可以正常点击
    const bool enabled =
        m_currentState == ConnectionState::Connected && !m_commandInFlight;
    m_startButton->setEnabled(enabled);
    m_stopButton->setEnabled(enabled);
    m_resetButton->setEnabled(enabled);
}

// 命令已发出：在表格追加一行“发送中”，记录 requestId -> 行号映射
void MainWindow::onCommandSent(quint32 requestId,
                               devicescope::protocol::CommandId commandId)
{
    // 追加一行“发送中”，requestId 同时写进 UserRole，行被淘汰时可反查。
    const int row = m_commandTable->rowCount();
    m_commandTable->insertRow(row);
    m_commandTable->setItem(
        row, 0,
        new QTableWidgetItem(QDateTime::currentDateTime().toString(
            QStringLiteral("HH:mm:ss.zzz"))));
    m_commandTable->setItem(row, 1, new QTableWidgetItem(commandText(commandId)));
    auto *idItem = new QTableWidgetItem(QStringLiteral("#%1").arg(requestId));
    idItem->setData(Qt::UserRole, requestId);
    m_commandTable->setItem(row, 2, idItem);
    m_commandTable->setItem(row, 3, new QTableWidgetItem(tr("发送中")));
    m_commandTable->setItem(row, 4, new QTableWidgetItem(QStringLiteral("-")));
    m_commandTable->setItem(row, 5, new QTableWidgetItem(QStringLiteral("-")));

    m_commandRows.insert(requestId, row);   // 记住 requestId 对应的行号
    m_commandIds.insert(requestId, commandId); // 落盘时需要命令类型
    trimCommandRows();                      // 超限则淘汰最旧行
    m_commandTable->scrollToBottom();       // 滚动到最新行
}

// 收到 ACK（终态之一）：更新表格行、清在途标志、状态栏提示
void MainWindow::onCommandAcknowledged(quint32 requestId,
                                       devicescope::protocol::CommandId commandId,
                                       devicescope::protocol::AckResult result,
                                       const QString &message, qint64 latencyMs)
{
    const QString status = ackResultText(result);
    const QString latency =
        latencyMs >= 0 ? tr("%1 ms").arg(latencyMs) : QStringLiteral("-");

    // 终态落盘：ACK 自带命令类型，直接使用；随后移除待落盘的临时映射。
    m_commandIds.remove(requestId);
    m_storage->storeCommand(requestId, static_cast<int>(commandId),
                            commandResultCode(result), latencyMs, message);

    updateCommandRow(requestId, status, latency,
                     message.isEmpty() ? QStringLiteral("-") : message);

    // 收到终态，解除在途，恢复按钮
    m_commandInFlight = false;
    updateCommandButtons();

    if (result == devicescope::protocol::AckResult::Ok) {
        statusBar()->showMessage(
            tr("命令 %1 成功（#%2，%3 ms）")
                .arg(commandText(commandId))
                .arg(requestId)
                .arg(latencyMs),
            5000);
    } else {
        statusBar()->showMessage(
            tr("命令 %1 %2（#%3）：%4")
                .arg(commandText(commandId), status)
                .arg(requestId)
                .arg(message),
            5000);
    }
}

// 命令超时（终态之一）：标记超时、清在途、状态栏提示
void MainWindow::onCommandTimedOut(quint32 requestId)
{
    const auto idIt = m_commandIds.constFind(requestId);
    const int commandType = idIt != m_commandIds.constEnd()
                                ? static_cast<int>(idIt.value())
                                : -1;
    m_commandIds.remove(requestId);
    m_storage->storeCommand(requestId, commandType, CommandResultCode::Timeout, -1,
                            QStringLiteral("timeout"));

    updateCommandRow(requestId, tr("超时"), QStringLiteral("-"),
                     tr("超过 %1 秒未响应").arg(kCommandTimeoutMs / 1000));
    m_commandInFlight = false;
    updateCommandButtons();
    statusBar()->showMessage(tr("命令超时（#%1）").arg(requestId), 5000);
}

// 命令失败（终态之一）：可能发生在发出前（无表格行）或发出后
void MainWindow::onCommandFailed(quint32 requestId, const QString &reason)
{
    // 已记录命令类型说明命令发出过（例如断线失败）；否则属于根本没发出去。
    const auto idIt = m_commandIds.constFind(requestId);
    const bool wasSent = idIt != m_commandIds.constEnd();
    const int commandType = wasSent ? static_cast<int>(idIt.value()) : -1;
    m_commandIds.remove(requestId);
    m_storage->storeCommand(requestId, commandType,
                            wasSent ? CommandResultCode::Failed
                                    : CommandResultCode::NotSent,
                            -1, reason);

    // 已发出的命令会更新历史行；未发出的命令没有历史行，只走状态栏。
    updateCommandRow(requestId, tr("失败"), QStringLiteral("-"), reason);
    m_commandInFlight = false;
    updateCommandButtons();

    // 连接断开已经由别处提示过，这里不重复弹状态栏
    if (reason != QStringLiteral("连接断开")) {
        statusBar()->showMessage(
            tr("命令失败（#%1）：%2").arg(requestId).arg(reason), 5000);
    }
}

// 按 requestId 找到对应表格行，更新状态/延迟/消息三列
void MainWindow::updateCommandRow(quint32 requestId, const QString &status,
                                  const QString &latency, const QString &message)
{
    const auto it = m_commandRows.constFind(requestId);
    if (it == m_commandRows.constEnd()) {
        return;   // 找不到行（例如命令没发出去），直接返回
    }

    const int row = it.value();
    if (auto *item = m_commandTable->item(row, 3)) {
        item->setText(status);
    }
    if (auto *item = m_commandTable->item(row, 4)) {
        item->setText(latency);
    }
    if (auto *item = m_commandTable->item(row, 5)) {
        item->setText(message);
    }
}

// 历史行数超限时删最旧行，并同步修正行号映射
void MainWindow::trimCommandRows()
{
    while (m_commandTable->rowCount() > kMaxCommandRows) {
        // 删除第 0 行前，先从映射里移除它的 requestId
        if (const auto *item = m_commandTable->item(0, 2)) {
            const quint32 requestId = item->data(Qt::UserRole).toUInt();
            m_commandRows.remove(requestId);
            m_commandIds.remove(requestId);
        }
        m_commandTable->removeRow(0);
        // 删除第 0 行后，其余行的行号全部上移 1
        for (auto it = m_commandRows.begin(); it != m_commandRows.end(); ++it) {
            --it.value();
        }
    }
}

// 收到报警：按 alarmId 去重 -> 记历史 -> 活动列表增删 -> 日志/状态栏提示
void MainWindow::onAlarmReceived(const devicescope::protocol::Alarm &alarm)
{
    using devicescope::protocol::AlarmState;

    // 去重：同一 alarmId 的同一状态重复上报只处理一次。
    const auto it = m_lastAlarmStates.constFind(alarm.alarmId);
    if (it != m_lastAlarmStates.constEnd() && it.value() == alarm.state) {
        return;
    }
    m_lastAlarmStates.insert(alarm.alarmId, alarm.state);  // 记住该 alarmId 的最新状态

    // 去重通过后落盘：同一 alarmId 的同一状态不会重复写库。
    m_storage->storeAlarm(alarm);

    appendAlarmHistoryRow(alarm);  // 所有事件都进历史表(产生、消除等所有警告)

    // 产生Alarm的时间
    if (alarm.state == AlarmState::Raised) {
        addActiveAlarmRow(alarm);  // 触发：加入活动列表
        qCInfo(lcUi) << "alarm raised: id" << alarm.alarmId << "code" << alarm.code
                    << alarm.message;
        statusBar()->showMessage(
            tr("报警：%1（代码 %2，%3）")
                .arg(alarm.message)
                .arg(alarm.code)
                .arg(severityText(alarm.severity)),
            5000);
    } 
    else {
        removeActiveAlarmRow(alarm.alarmId);  // 解除：从活动列表移除
        qCInfo(lcUi) << "alarm cleared: id" << alarm.alarmId << "code" << alarm.code
                    << alarm.message;
        statusBar()->showMessage(tr("报警解除：%1").arg(alarm.message), 5000);
    }
}

// 在活动报警表末尾追加一行，并记录 alarmId -> 行号映射
void MainWindow::addActiveAlarmRow(const devicescope::protocol::Alarm &alarm)
{
    if (m_activeAlarmRows.contains(alarm.alarmId)) {
        return;  // 理论上不会发生，去重已在 onAlarmReceived 完成
    }

    const int row = m_activeAlarmTable->rowCount();
    m_activeAlarmTable->insertRow(row);

    // 严重等级和消息按等级上色，便于一眼区分
    auto *severityItem = new QTableWidgetItem(severityText(alarm.severity));
    auto *messageItem = new QTableWidgetItem(alarm.message);
    severityItem->setForeground(severityColor(alarm.severity));
    messageItem->setForeground(severityColor(alarm.severity));

    m_activeAlarmTable->setItem(row, 0,
                                new QTableWidgetItem(formatTimestamp(alarm.timestampMs)));
    m_activeAlarmTable->setItem(row, 1, new QTableWidgetItem(QString::number(alarm.code)));
    m_activeAlarmTable->setItem(row, 2, severityItem);
    m_activeAlarmTable->setItem(row, 3, messageItem);

    m_activeAlarmRows.insert(alarm.alarmId, row);  // 记住行号，解除时用
    m_activeAlarmTable->scrollToBottom();
}

// 按 alarmId 删除活动报警行，并修正其后所有行的行号映射
void MainWindow::removeActiveAlarmRow(quint32 alarmId)
{
    const auto it = m_activeAlarmRows.find(alarmId);
    if (it == m_activeAlarmRows.end()) {
        return;  // 没有对应活动行（例如从未 raise 过）
    }

    const int row = it.value();              // 先取出该 alarmId 对应的行号（erase 后 it 就失效了）
    m_activeAlarmRows.erase(it);             // 从映射里移除这条记录，防止后续再按 alarmId 找到已删的行
    m_activeAlarmTable->removeRow(row);      // 再从表格里真正删掉这一行

    // 删除行后，后续行的行号整体前移。
    for (auto remaining = m_activeAlarmRows.begin(); remaining != m_activeAlarmRows.end();
         ++remaining) {
        if (remaining.value() > row) {
            --remaining.value();
        }
    }
}

// 在历史报警表末尾追加一行；超限时删最旧行，保持内存有界
void MainWindow::appendAlarmHistoryRow(const devicescope::protocol::Alarm &alarm)
{
    const int row = m_alarmHistoryTable->rowCount();
    m_alarmHistoryTable->insertRow(row);

    auto *severityItem = new QTableWidgetItem(severityText(alarm.severity));
    auto *messageItem = new QTableWidgetItem(alarm.message);
    severityItem->setForeground(severityColor(alarm.severity));
    messageItem->setForeground(severityColor(alarm.severity));

    m_alarmHistoryTable->setItem(row, 0,
                                 new QTableWidgetItem(formatTimestamp(alarm.timestampMs)));
    m_alarmHistoryTable->setItem(row, 1, new QTableWidgetItem(QString::number(alarm.code)));
    m_alarmHistoryTable->setItem(row, 2, severityItem);
    m_alarmHistoryTable->setItem(row, 3, messageItem);
    m_alarmHistoryTable->setItem(row, 4, new QTableWidgetItem(alarmStateText(alarm.state)));

    // 历史无限增长没有意义，超出上限时删最旧事件。
    while (m_alarmHistoryTable->rowCount() > kMaxAlarmHistoryRows) {
        m_alarmHistoryTable->removeRow(0);
    }
    m_alarmHistoryTable->scrollToBottom();
}

// 清空活动报警与去重状态（重连/新会话时调用）
void MainWindow::clearActiveAlarms()
{
    if (m_activeAlarmTable != nullptr) {
        m_activeAlarmTable->setRowCount(0);  // 清表格
    }
    m_activeAlarmRows.clear();   // 清行号映射
    m_lastAlarmStates.clear();   // 新会话的 alarmId 可能重复使用，去重状态必须重置
}