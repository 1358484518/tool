#include "SerialAssistant.h"
#include "AssistChannel.h"
#include "FastTextView.h"
#include "ModbusSlave.h"
#include "ModbusSlavePanel.h"
#include "SerialManager.h"
#include "SettingsWidget.h"
#include "common/ProtocolUtils.h"
#include "YmodemProtocol.h"

#include <QAbstractItemView>
#include <QDateTime>
#include <QDialog>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaObject>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollBar>
#include <QSettings>
#include <QTextCodec>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <algorithm>

namespace {

constexpr int kMinBaudRate = 50;        // 自定义波特率下限
constexpr int kMaxBaudRate = 12000000;  // 自定义波特率上限，再大的数多半不是串口速率

const char kSendTabStyle[] =
    "QTabWidget::pane { border: 1px solid #90CAF9; background: #ffffff; }"
    "QTabBar::tab {"
    "  background: #f5f5f5; color: #424242;"
    "  border: 1px solid #e0e0e0; border-bottom: none;"
    "  padding: 3px 12px; margin-right: 2px;"
    "}"
    "QTabBar::tab:selected {"
    "  background: #2196F3; color: white;"
    "  border: 1px solid #2196F3; border-bottom: none;"
    "}"
    "QTabBar::tab:hover:!selected { background: #E3F2FD; color: #1565C0; }";

const QList<int> &builtinBaudRates()  // 固定波特率，按数值从小到大
{
    static const QList<int> rates = {
        1200, 2400, 4800, 9600,
        19200, 38400, 43000, 57600, 76800,
        115200, 128000, 230400, 256000,
        460800, 921600,
        1000000, 1500000, 2000000, 3000000
    };
    return rates;
}

bool isBuiltinBaudRate(int baud)  // 是否为下拉里的固定档
{
    return builtinBaudRates().contains(baud);
}

/**
 * 开始传输前的选择。只返回发送或接收，不碰链路。
 */
class YmodemChoiceDialog : public QDialog
{
public:
    static const int SendChoice = 1;      // 用户点了发送
    static const int ReceiveChoice = 2;   // 用户点了接收

    explicit YmodemChoiceDialog(QWidget *parent);  // 发送、接收、取消三个按钮
    int choice() const;                            // 取消时为 0

protected:
    void changeEvent(QEvent *event) override;      // 语言切换时重写按钮文字

private:
    void retranslate();     // 按当前语言写标题和按钮
    void choose(int which); // 记下选择并关闭窗口

    QPushButton *m_sendBtn = nullptr;    // 发送
    QPushButton *m_recvBtn = nullptr;    // 接收
    QPushButton *m_cancelBtn = nullptr;  // 取消，不启动传输
    int m_choice = 0;                    // SendChoice、ReceiveChoice，取消为 0
};

YmodemChoiceDialog::YmodemChoiceDialog(QWidget *parent)
    : QDialog(parent)
{
    auto *layout = new QVBoxLayout(this);
    auto *row = new QHBoxLayout();
    m_sendBtn = new QPushButton(this);
    m_recvBtn = new QPushButton(this);
    m_cancelBtn = new QPushButton(this);
    row->addWidget(m_sendBtn);
    row->addWidget(m_recvBtn);
    row->addWidget(m_cancelBtn);
    layout->addLayout(row);
    connect(m_sendBtn, &QPushButton::clicked, this, [this]() { choose(SendChoice); });
    connect(m_recvBtn, &QPushButton::clicked, this, [this]() { choose(ReceiveChoice); });
    connect(m_cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    retranslate();
    setMinimumWidth(280);
}

int YmodemChoiceDialog::choice() const
{
    return m_choice;
}

void YmodemChoiceDialog::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslate();
    QDialog::changeEvent(event);
}

void YmodemChoiceDialog::retranslate()
{
    setWindowTitle(tr("YMODEM"));
    m_sendBtn->setText(tr("Send"));
    m_recvBtn->setText(tr("Receive"));
    m_cancelBtn->setText(tr("Cancel"));
}

void YmodemChoiceDialog::choose(int which)
{
    m_choice = which;
    accept();
}

} // namespace

SerialAssistant::SerialAssistant(QWidget *parent)
    : QWidget(parent)
    , m_isConnected(false)
    , m_paused(false)
    , m_rxBytes(0)
    , m_txBytes(0)
{
    setupUi();
    populateBaudRates();
    populateDataBits();
    populateParity();
    populateStopBits();
    populateFlowControl();
    populateLineEndings();

    m_autoSendTimer = new QTimer(this);
    m_autoSendTimer->setSingleShot(false);
    connect(m_autoSendTimer, &QTimer::timeout, this, &SerialAssistant::onAutoSendTimer);
    m_uiFlushTimer = new QTimer(this);
    m_uiFlushTimer->setSingleShot(true);
    connect(m_uiFlushTimer, &QTimer::timeout, this, [this]() { flushUiPending(); });
    connect(m_multiSendTable,&QTableWidget::cellDoubleClicked,this,&SerialAssistant::onDoubleSendSelected);
    updatePortList(QSerialPortInfo::availablePorts());
    setWindowTitle(tr("Serial Debug Assistant"));
    loadSettings();
    startSerialBackend();
    m_modbus = new ModbusSession(ModbusParser::Mode::Rtu, this);
    m_modbus->bind(m_serial);
    connect(m_modbusPanel, &ModbusSlavePanel::configChanged, this, &SerialAssistant::syncModbus);
    connect(m_modbus, &ModbusSession::replyReady, this, &SerialAssistant::onModbusReply);
    connect(m_modbus, &ModbusSession::masterReady, this, &SerialAssistant::onMasterFrame);
    connect(m_modbus, &ModbusSession::masterDone, this, [this](bool, bool, const QString &, int, const QVector<quint16> &) {
        m_quietModbusRx = false;
    });
    connect(m_modbus, &ModbusSession::slaveWritten, m_modbusPanel, &ModbusSlavePanel::applyWritten);
    m_masterPanel->setSession(m_modbus);
    syncModbus();
}

SerialAssistant::~SerialAssistant()
{
    if (m_autoSendTimer->isActive())
        m_autoSendTimer->stop();
    flushUiPending();
    exportCsvFile(QStringLiteral("./system_control.csv"), false);
    saveSettings();
    // 先停协议线程，再在串口线程里销毁后端。顺序反了，YModem 还会往已经关掉的口写。
    stopYmodemTransfer();
    shutdownSerial();
}

IoSource *SerialAssistant::ioSource() const
{
    return m_serial;
}

void SerialAssistant::startSerialBackend()
{
    // 有 parent 的 QObject 不能 moveToThread，所以后端不挂在页面下面。
    m_serialThread = new QThread(this);
    m_serial = new SerialManager;
    m_serial->moveToThread(m_serialThread);
    connect(m_serialThread, &QThread::started, m_serial, &SerialManager::initWorker);
    m_serialThread->start();

    connect(m_serial, &IoSource::ioDataReceived, this, &SerialAssistant::onIoData, Qt::QueuedConnection);
    connect(m_serial, &SerialManager::portConnected, this, &SerialAssistant::onPortConnected, Qt::QueuedConnection);
    connect(m_serial, &SerialManager::portDisconnected, this, &SerialAssistant::onPortDisconnected, Qt::QueuedConnection);
    connect(m_serial, &SerialManager::openResult, this, &SerialAssistant::onOpenResult, Qt::QueuedConnection);
    connect(m_serial, &SerialManager::errorOccurred, this, &SerialAssistant::onSerialError, Qt::QueuedConnection);
}

void SerialAssistant::shutdownSerial()
{
    if (!m_serial)
        return;
    m_serial->disconnect();
    disconnect(this, nullptr, m_serial, nullptr);

    SerialManager *worker = m_serial;
    m_serial = nullptr;
    // 后端一直待在工作线程：就地 close + delete，不要 move 回界面线程。
    if (m_serialThread && m_serialThread->isRunning() && worker->thread() == m_serialThread) {
        QMetaObject::invokeMethod(worker, [worker]() {
            worker->close();
            delete worker;
        }, Qt::BlockingQueuedConnection);
        m_serialThread->quit();
        m_serialThread->wait(5000);
    } else {
        delete worker;
    }
}

void SerialAssistant::requestOpen()
{
    if (!m_serial)
        return;
    SerialManager::SerialConfig config;
    config.portName = selectedPortName();
    config.baudRate = selectedBaudRate();
    config.dataBits = selectedDataBits();
    config.parity = selectedParity();
    config.stopBits = selectedStopBits();
    config.flowControl = selectedFlowControl();
    config.autoReconnect = autoReconnectEnabled();
    config.reconnectIntervalMs = reconnectInterval();
    // 连续来数据时按 16 毫秒打成一包，避免界面每个字节刷一次。
    config.readBufferTimeoutMs = 16;
    QMetaObject::invokeMethod(m_serial, "openWithConfig", Qt::QueuedConnection,
                              Q_ARG(SerialManager::SerialConfig, config));
}

void SerialAssistant::requestClose()
{
    if (!m_serial)
        return;
    QMetaObject::invokeMethod(m_serial, "close", Qt::QueuedConnection);
}

void SerialAssistant::requestSend(const QByteArray &data)
{
    if (!m_serial || data.isEmpty())
        return;
    QMetaObject::invokeMethod(m_serial, "sendBinary", Qt::QueuedConnection,
                              Q_ARG(QByteArray, data));
}

void SerialAssistant::onPortConnected()
{
    setConnectionState(true);
    showStatusMessage(tr("Connected to %1").arg(selectedPortName()));
}

void SerialAssistant::onPortDisconnected(bool manualClose)
{
    setConnectionState(false);
    // 主动关闭已经停掉重连，不能再提示正在重连。
    if (!manualClose && autoReconnectEnabled())
        showStatusMessage(tr("Port lost, reconnecting..."));
    else
        showStatusMessage(tr("Disconnected"));
    stopYmodemTransfer();
}

void SerialAssistant::onOpenResult(bool ok, const QString &errorString)
{
    if (ok)
        return;
    showStatusMessage(tr("Open failed: %1").arg(errorString));
    QMessageBox::warning(this, tr("Error"), tr("Failed to open port: %1").arg(errorString));
}

void SerialAssistant::onSerialError(int, const QString &errorString)
{
    showStatusMessage(tr("Error: %1").arg(errorString));
}

void SerialAssistant::onSaveLog()
{
    const QString fileName = QFileDialog::getSaveFileName(
        this, tr("Save Log"),
        SettingsWidget::logFilePath(QStringLiteral("seriallog.txt")),
        tr("Text Files (*.txt);;All Files (*)"));
    if (fileName.isEmpty())
        return;
    QFile file(fileName);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(m_receiveText->rawLog());
        file.close();
        showStatusMessage(tr("Log saved to %1").arg(fileName));
    } else {
        QMessageBox::warning(this, tr("Error"), tr("Failed to save file"));
    }
}

void SerialAssistant::startYmodemSend(const QString &filePath)
{
    stopYmodemTransfer();
    if (!m_serial)
        return;
    m_ymodem = new YmodemProtocol(this);
    // 协议不持有链路。收发都排队：发送槽在串口线程写完才返回，结束前最后一包已经出去。
    connect(m_serial, &IoSource::ioDataReceived, m_ymodem, &YmodemProtocol::onIoData, Qt::QueuedConnection);
    connect(m_ymodem, &YmodemProtocol::bytesOut, m_serial,
            static_cast<void (IoSource::*)(const QByteArray &)>(&IoSource::sendIoData),
            Qt::BlockingQueuedConnection);
    // 上屏走界面线程，不堵协议线程，也不再写一次串口。
    connect(m_ymodem, &YmodemProtocol::bytesOut, this, &SerialAssistant::onYmodemBytesOut, Qt::QueuedConnection);
    connect(m_ymodem, &YmodemProtocol::fileProgress, this, [this](const QString &name, qint64 done, qint64 total) {
        if (total > 0) {
            showStatusMessage(tr("YMODEM %1: %2% (%3/%4 bytes)").arg(name).arg(done * 100 / total).arg(done).arg(total));
        } else {
            showStatusMessage(tr("YMODEM %1: %2 bytes").arg(name).arg(done));
        }
    }, Qt::QueuedConnection);
    connect(m_ymodem, &YmodemProtocol::transferFinished, this, &SerialAssistant::onYmodemFinished, Qt::QueuedConnection);
    m_ymodemActive = true;
    m_ymodemSending = true;
    updateYmodemButton();
    m_ymodem->startSend(filePath);
    showStatusMessage(tr("Waiting for YMODEM receiver..."));
}

void SerialAssistant::startYmodemReceive(const QString &directory)
{
    stopYmodemTransfer();
    if (!m_serial)
        return;
    m_ymodem = new YmodemProtocol(this);
    connect(m_serial, &IoSource::ioDataReceived, m_ymodem, &YmodemProtocol::onIoData, Qt::QueuedConnection);
    connect(m_ymodem, &YmodemProtocol::bytesOut, m_serial,
            static_cast<void (IoSource::*)(const QByteArray &)>(&IoSource::sendIoData),
            Qt::BlockingQueuedConnection);
    connect(m_ymodem, &YmodemProtocol::bytesOut, this, &SerialAssistant::onYmodemBytesOut, Qt::QueuedConnection);
    connect(m_ymodem, &YmodemProtocol::fileProgress, this, [this](const QString &name, qint64 done, qint64 total) {
        if (total > 0) {
            showStatusMessage(tr("YMODEM %1: %2% (%3/%4 bytes)").arg(name).arg(done * 100 / total).arg(done).arg(total));
        } else {
            showStatusMessage(tr("YMODEM %1: %2 bytes").arg(name).arg(done));
        }
    }, Qt::QueuedConnection);
    connect(m_ymodem, &YmodemProtocol::transferFinished, this, &SerialAssistant::onYmodemFinished, Qt::QueuedConnection);
    m_ymodemActive = true;
    m_ymodemSending = false;
    updateYmodemButton();
    m_ymodem->startReceive(directory);
    showStatusMessage(tr("Waiting for YMODEM sender..."));
}

void SerialAssistant::stopYmodemTransfer()
{
    if (!m_ymodem)
        return;
    YmodemProtocol *proto = m_ymodem;
    m_ymodem = nullptr;
    m_ymodemActive = false;
    proto->requestCancel();
    if (proto->isRunning())
        proto->wait(8000);
    if (m_serial) {
        disconnect(m_serial, &IoSource::ioDataReceived, proto, &YmodemProtocol::onIoData);
        disconnect(proto, &YmodemProtocol::bytesOut, m_serial, nullptr);
    }
    disconnect(proto, nullptr, this, nullptr);
    delete proto;
    updateYmodemButton();
}

void SerialAssistant::updateYmodemButton()
{
    if (!m_ymodemBtn)
        return;
    m_ymodemBtn->setText(m_ymodemActive ? tr("Cancel") : tr("YMODEM"));
    m_ymodemBtn->setEnabled(m_isConnected);
}

void SerialAssistant::onYmodemFinished(const QString &name, int result, qint64 bytes)
{
    const bool sending = m_ymodemSending;
    if (result == YmodemProtocol::Ok) {
        if (sending)
            showStatusMessage(tr("YMODEM send success: %1, %2 bytes").arg(name).arg(bytes));
        else
            showStatusMessage(tr("YMODEM receive success: %1, %2 bytes").arg(name).arg(bytes));
    } else if (result == YmodemProtocol::IdleTimeout) {
        showStatusMessage(tr("YMODEM timed out after 5 seconds"));
    } else if (result == YmodemProtocol::LocalAbort) {
        showStatusMessage(tr("YMODEM cancelled"));
    } else {
        showStatusMessage(tr("YMODEM failed: %1, error: %2").arg(name).arg(result));
    }
    stopYmodemTransfer();
}

void SerialAssistant::setupUi()
{
    m_mainLayout = new QHBoxLayout(this);
    m_mainLayout->setSpacing(6);
    m_mainLayout->setContentsMargins(6, 6, 6, 6);

    // ========== Left Panel (pure text area) ==========
    m_leftPanel = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(m_leftPanel);
    leftLayout->setSpacing(4);
    leftLayout->setContentsMargins(0, 0, 0, 0);

    // Receive area (2/3 height)
    m_receiveText = new FastTextView(m_leftPanel);
    m_assist = new AssistChannel(m_receiveText, this);
    m_receiveText->setStyleSheet(
        QStringLiteral("QPlainTextEdit { background-color: #ffffff; color: #000000; border: 1px solid #c0c0c0; }"));
    leftLayout->addWidget(m_receiveText, 2);

    // Send Tab Widget (1/3 height)
    m_sendTab = new QTabWidget(m_leftPanel);
    m_sendTab->setMinimumHeight(360);
    m_sendTab->setStyleSheet(QString::fromLatin1(kSendTabStyle));
    m_sendTab->tabBar()->setDrawBase(false);
    m_sendTab->tabBar()->setElideMode(Qt::ElideNone);

    // Tab 1: Single Send
    m_singleSendPage = new QWidget(m_sendTab);
    auto *singleLayout = new QHBoxLayout(m_singleSendPage);
    singleLayout->setSpacing(4);
    singleLayout->setContentsMargins(4, 4, 4, 4);

    m_sendText = new QPlainTextEdit(m_singleSendPage);
    m_sendText->setFont(QFont("Consolas", 10));
    m_sendText->setPlaceholderText(tr("Enter command to send... (Ctrl+Enter to send)"));
    m_sendText->installEventFilter(this);
    singleLayout->addWidget(m_sendText, 1);

    auto *singleBtnCol = new QVBoxLayout();
    singleBtnCol->setSpacing(4);
    m_sendBtn = new QPushButton(tr("Send"), m_singleSendPage);
    m_sendBtn->setMinimumWidth(70);
    m_sendBtn->setEnabled(false);
    m_sendBtn->setStyleSheet("QPushButton { background-color: #2196F3; color: white; font-weight: bold; padding: 4px; border-radius: 2px; } QPushButton:hover { background-color: #1E88E5; } QPushButton:disabled { background-color: #90CAF9; }");
    singleBtnCol->addWidget(m_sendBtn);

    m_clearSendBtn = new QPushButton(tr("Clear"), m_singleSendPage);
    m_clearSendBtn->setMinimumWidth(70);
    connect(m_clearSendBtn, &QPushButton::clicked, m_sendText, &QPlainTextEdit::clear);
    singleBtnCol->addWidget(m_clearSendBtn);
    singleBtnCol->addStretch();
    singleLayout->addLayout(singleBtnCol);
    m_sendTab->addTab(m_singleSendPage, tr("Single Send"));

    // Tab 2: Multi Send
    m_multiSendPage = new QWidget(m_sendTab);
    auto *multiLayout = new QVBoxLayout(m_multiSendPage);
    multiLayout->setSpacing(4);
    multiLayout->setContentsMargins(4, 4, 4, 4);

    auto *multiToolbar = new QHBoxLayout();
    multiToolbar->setSpacing(4);
    m_multiAddBtn = new QPushButton(tr("Add"), m_multiSendPage);
    m_multiAddBtn->setMaximumWidth(55);
    multiToolbar->addWidget(m_multiAddBtn);
    m_multiDelBtn = new QPushButton(tr("Del"), m_multiSendPage);
    m_multiDelBtn->setMaximumWidth(55);
    multiToolbar->addWidget(m_multiDelBtn);
    m_multiImportBtn = new QPushButton(tr("Import"), m_multiSendPage);
    m_multiImportBtn->setMaximumWidth(60);
    multiToolbar->addWidget(m_multiImportBtn);
    m_multiExportBtn = new QPushButton(tr("Export"), m_multiSendPage);
    m_multiExportBtn->setMaximumWidth(60);
    multiToolbar->addWidget(m_multiExportBtn);
    multiToolbar->addStretch();
    m_intLabel = new QLabel(tr("Int:"), m_multiSendPage);
    multiToolbar->addWidget(m_intLabel);
    m_multiSendIntervalSpin = new QSpinBox(m_multiSendPage);
    m_multiSendIntervalSpin->setRange(0, 5000);
    m_multiSendIntervalSpin->setValue(1000);
    m_multiSendIntervalSpin->setSuffix(tr("ms"));
    m_multiSendIntervalSpin->setMaximumWidth(70);
    multiToolbar->addWidget(m_multiSendIntervalSpin);
    m_multiSendBtn = new QPushButton(tr("Send"), m_multiSendPage);
    m_multiSendBtn->setEnabled(false);
    m_multiSendBtn->setMinimumWidth(60);
    m_multiSendBtn->setStyleSheet("QPushButton { background-color: #2196F3; color: white; font-weight: bold; padding: 4px; border-radius: 2px; } QPushButton:hover { background-color: #1E88E5; } QPushButton:disabled { background-color: #90CAF9; }");
    multiToolbar->addWidget(m_multiSendBtn);
    multiLayout->addLayout(multiToolbar);

    // Multi send table with Note column
    m_multiSendTable = new QTableWidget(m_multiSendPage);
    m_multiSendTable->setColumnCount(4);
    m_multiSendTable->setRowCount(0);
    m_multiSendTable->setHorizontalHeaderLabels({QString(), tr("No."), tr("Command"), tr("Note")});
    if (QTableWidgetItem *noHeader = m_multiSendTable->horizontalHeaderItem(1))
        noHeader->setToolTip(tr("Double-click the number to send this row"));
    m_multiSendTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_multiSendTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_multiSendTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_multiSendTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_multiSendTable->verticalHeader()->setVisible(false);
    m_multiSendTable->setFont(QFont("Consolas", 9));
    m_multiSendTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_multiSendTable->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    multiLayout->addWidget(m_multiSendTable, 1);

    m_sendTab->addTab(m_multiSendPage, tr("Multi Send"));

    m_modbusPage = new QWidget(m_sendTab);
    auto *modbusLayout = new QVBoxLayout(m_modbusPage);
    modbusLayout->setContentsMargins(0, 0, 0, 0);
    m_modbusPanel = new ModbusSlavePanel(m_modbusPage);
    modbusLayout->addWidget(m_modbusPanel);
    m_sendTab->addTab(m_modbusPage, tr("Modbus Slave"));
    m_masterPanel = new ModbusMasterPanel(m_sendTab);
    m_sendTab->addTab(m_masterPanel, tr("Modbus Master"));
    leftLayout->addWidget(m_sendTab, 1);
    m_mainLayout->addWidget(m_leftPanel, 5);

    // ========== Right Panel (grouped layout) ==========
    m_rightPanel = new QWidget(this);
    m_rightPanel->setMaximumWidth(220);
    auto *rightLayout = new QVBoxLayout(m_rightPanel);
    rightLayout->setSpacing(6);
    rightLayout->setContentsMargins(4, 0, 0, 0);

    // --- Group 1: Port parameters ---
    m_portGroup = new QGroupBox(tr("Port Config"), m_rightPanel);
    auto *portGrid = new QGridLayout(m_portGroup);
    portGrid->setSpacing(4);
    portGrid->setContentsMargins(6, 14, 6, 6);

    int r = 0;
    m_portLabel = new QLabel(tr("Port:"), m_portGroup);
    portGrid->addWidget(m_portLabel, r, 0, Qt::AlignLeft);
    auto *portLayout = new QHBoxLayout();
    portLayout->setSpacing(2);
    m_portCombo = new QComboBox(m_portGroup);
    m_portCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_portCombo->view()->setMinimumWidth(280);
    portLayout->addWidget(m_portCombo, 1);
    m_refreshBtn = new QPushButton(QStringLiteral("⟳"), m_portGroup);
    m_refreshBtn->setToolTip(tr("Refresh port list"));
    m_refreshBtn->setMaximumWidth(26);
    portLayout->addWidget(m_refreshBtn);
    portGrid->addLayout(portLayout, r, 1);
    r++;

    m_baudLabel = new QLabel(tr("Baud:"), m_portGroup);
    portGrid->addWidget(m_baudLabel, r, 0, Qt::AlignLeft);
    m_baudCombo = new QComboBox(m_portGroup);
    portGrid->addWidget(m_baudCombo, r, 1);
    r++;

    m_stopLabel = new QLabel(tr("Stop:"), m_portGroup);
    portGrid->addWidget(m_stopLabel, r, 0, Qt::AlignLeft);
    m_stopBitsCombo = new QComboBox(m_portGroup);
    portGrid->addWidget(m_stopBitsCombo, r, 1);
    r++;

    m_dataLabel = new QLabel(tr("Data:"), m_portGroup);
    portGrid->addWidget(m_dataLabel, r, 0, Qt::AlignLeft);
    m_dataBitsCombo = new QComboBox(m_portGroup);
    portGrid->addWidget(m_dataBitsCombo, r, 1);
    r++;

    m_parityLabel = new QLabel(tr("Parity:"), m_portGroup);
    portGrid->addWidget(m_parityLabel, r, 0, Qt::AlignLeft);
    m_parityCombo = new QComboBox(m_portGroup);
    portGrid->addWidget(m_parityCombo, r, 1);
    r++;

    m_flowLabel = new QLabel(tr("Flow:"), m_portGroup);
    portGrid->addWidget(m_flowLabel, r, 0, Qt::AlignLeft);
    m_flowCombo = new QComboBox(m_portGroup);
    portGrid->addWidget(m_flowCombo, r, 1);
    r++;

    auto *pinRow = new QHBoxLayout();
    pinRow->setSpacing(10);
    m_dtrCheck = new QCheckBox(tr("DTR"), m_portGroup);
    m_dtrCheck->setEnabled(false);
    pinRow->addWidget(m_dtrCheck);
    m_rtsCheck = new QCheckBox(tr("RTS"), m_portGroup);
    m_rtsCheck->setEnabled(false);
    pinRow->addWidget(m_rtsCheck);
    pinRow->addStretch();
    portGrid->addLayout(pinRow, r, 0, 1, 2);
    r++;

    m_autoReconnectCheck = new QCheckBox(tr("Auto Reconnect"), m_portGroup);
    m_autoReconnectCheck->setChecked(true);
    portGrid->addWidget(m_autoReconnectCheck, r, 0, 1, 2);
    rightLayout->addWidget(m_portGroup);

    // Open/Close button
    m_openCloseBtn = new QPushButton(tr("Open Port"), m_rightPanel);
    m_openCloseBtn->setMinimumHeight(28);
    m_openCloseBtn->setStyleSheet("QPushButton { background-color: #4CAF50; color: white; font-weight: bold; padding: 3px; border-radius: 2px; } QPushButton:hover { background-color: #43A047; }");
    rightLayout->addWidget(m_openCloseBtn);

    m_ymodemBtn = new QPushButton(tr("YMODEM"), m_rightPanel);
    m_ymodemBtn->setMinimumHeight(28);
    m_ymodemBtn->setEnabled(false); // 默认未连接时禁用
    m_ymodemBtn->setStyleSheet("QPushButton { background-color: #FF9800; color: white; font-weight: bold; padding: 3px; border-radius: 2px; } QPushButton:hover { background-color: #FB8C00; } QPushButton:disabled { background-color: #FFCC80; }");
    connect(m_ymodemBtn, &QPushButton::clicked, this, &SerialAssistant::onYmodemClicked);
    rightLayout->addWidget(m_ymodemBtn);

    // Separator
    auto *line1 = new QFrame(m_rightPanel);
    line1->setFrameShape(QFrame::HLine);
    line1->setFrameShadow(QFrame::Sunken);
    rightLayout->addWidget(line1);

    // --- Group 2: Send settings ---
    m_sendGroup = new QGroupBox(tr("Send Settings"), m_rightPanel);
    auto *sendGrid = new QGridLayout(m_sendGroup);
    sendGrid->setSpacing(4);
    sendGrid->setContentsMargins(6, 14, 6, 6);
    r = 0;

    m_autoSendCheck = new QCheckBox(tr("Timed Send"), m_sendGroup);
    sendGrid->addWidget(m_autoSendCheck, r, 0, 1, 2);
    r++;

    auto *intervalRow = new QHBoxLayout();
    intervalRow->setSpacing(4);
    m_intervalLabel = new QLabel(tr("Interval:"), m_sendGroup);
    intervalRow->addWidget(m_intervalLabel);
    m_autoSendIntervalSpin = new QSpinBox(m_sendGroup);
    m_autoSendIntervalSpin->setRange(10, 60000);
    m_autoSendIntervalSpin->setValue(1000);
    m_autoSendIntervalSpin->setSuffix(tr("ms"));
    intervalRow->addWidget(m_autoSendIntervalSpin, 1);
    sendGrid->addLayout(intervalRow, r, 0, 1, 2);
    r++;

    m_hexSendCheck = new QCheckBox(tr("Hex Send"), m_sendGroup);
    sendGrid->addWidget(m_hexSendCheck, r, 0);
    m_addCrc16Check = new QCheckBox(tr("Add CRC16 (Modbus)"), m_sendGroup);
    sendGrid->addWidget(m_addCrc16Check, r, 1);
    r++;

    auto *endRow = new QHBoxLayout();
    endRow->setSpacing(4);
    m_lineEndLabel = new QLabel(tr("Line End:"), m_sendGroup);
    endRow->addWidget(m_lineEndLabel);
    m_lineEndingCombo = new QComboBox(m_sendGroup);
    endRow->addWidget(m_lineEndingCombo, 1);
    sendGrid->addLayout(endRow, r, 0, 1, 2);
    rightLayout->addWidget(m_sendGroup);

    // Separator
    auto *line2 = new QFrame(m_rightPanel);
    line2->setFrameShape(QFrame::HLine);
    line2->setFrameShadow(QFrame::Sunken);
    rightLayout->addWidget(line2);

    // --- Group 3: Receive settings ---
    m_recvGroup = new QGroupBox(tr("Receive Settings"), m_rightPanel);
    auto *recvGrid = new QGridLayout(m_recvGroup);
    recvGrid->setSpacing(4);
    recvGrid->setContentsMargins(6, 14, 6, 6);
    recvGrid->setColumnStretch(0, 1);
    recvGrid->setColumnStretch(1, 1);
    r = 0;

    auto *recvBtnRow = new QHBoxLayout();
    recvBtnRow->setSpacing(4);
    m_saveLogBtn = new QPushButton(tr("Save Log"), m_recvGroup);
    recvBtnRow->addWidget(m_saveLogBtn);
    m_clearReceiveBtn = new QPushButton(tr("Clear Recv"), m_recvGroup);
    recvBtnRow->addWidget(m_clearReceiveBtn);
    recvGrid->addLayout(recvBtnRow, r, 0, 1, 2);
    r++;

    m_hexReceiveCheck = new QCheckBox(tr("Hex Disp"), m_recvGroup);
    recvGrid->addWidget(m_hexReceiveCheck, r, 0);
    m_timestampCheck = new QCheckBox(tr("Timestamp"), m_recvGroup);
    recvGrid->addWidget(m_timestampCheck, r, 1);
    r++;

    m_autoScrollCheck = new QCheckBox(tr("Auto Scroll"), m_recvGroup);
    m_autoScrollCheck->setChecked(true);
    recvGrid->addWidget(m_autoScrollCheck, r, 0);
    m_autoWrapCheck = new QCheckBox(tr("Wrap"), m_recvGroup);
    recvGrid->addWidget(m_autoWrapCheck, r, 1);
    r++;

    m_pauseCheck = new QCheckBox(tr("Pause Display"), m_recvGroup);
    recvGrid->addWidget(m_pauseCheck, r, 0);
    m_showSendCheck = new QCheckBox(tr("Show Send"), m_recvGroup);
    m_showSendCheck->setChecked(true);
    recvGrid->addWidget(m_showSendCheck, r, 1);
    r++;
    m_autoSaveCheck = new QCheckBox(tr("Auto Save"), m_recvGroup);
    m_autoSaveCheck->setToolTip(tr("Append raw bytes to serial_auto.txt in the log directory"));
    recvGrid->addWidget(m_autoSaveCheck, r, 0);
    rightLayout->addWidget(m_recvGroup);

    // Reset Counter button
    m_resetCounterBtn = new QPushButton(tr("Reset Counter"), m_rightPanel);
    rightLayout->addWidget(m_resetCounterBtn);

    // Separator
    auto *line3 = new QFrame(m_rightPanel);
    line3->setFrameShape(QFrame::HLine);
    line3->setFrameShadow(QFrame::Sunken);
    rightLayout->addWidget(line3);

    // Status area
    auto *countRow = new QHBoxLayout();
    countRow->setSpacing(10);
    m_rxCountLabel = new QLabel(tr("R: %1 B").arg(0), m_rightPanel);
    countRow->addWidget(m_rxCountLabel);
    m_txCountLabel = new QLabel(tr("S: %1 B").arg(0), m_rightPanel);
    countRow->addWidget(m_txCountLabel);
    countRow->addStretch();
    rightLayout->addLayout(countRow);

    m_statusLabel = new QLabel(tr("● Disconnected"), m_rightPanel);
    m_statusLabel->setStyleSheet("QLabel { color: #f44336; font-weight: bold; }");
    rightLayout->addWidget(m_statusLabel);

    m_portInfoLabel = new QLabel("", m_rightPanel);
    m_portInfoLabel->setWordWrap(true);
    rightLayout->addWidget(m_portInfoLabel);

    rightLayout->addStretch();
    m_mainLayout->addWidget(m_rightPanel);

    // ========== Connections ==========
    connect(m_openCloseBtn, &QPushButton::clicked, this, &SerialAssistant::onOpenCloseClicked);
    connect(m_sendBtn, &QPushButton::clicked, this, &SerialAssistant::onSendClicked);
    connect(m_clearReceiveBtn, &QPushButton::clicked, this, [this]() {
        m_receiveText->clear();
    });
    connect(m_saveLogBtn, &QPushButton::clicked, this, &SerialAssistant::onSaveLog);
    connect(m_refreshBtn, &QPushButton::clicked, this, [this]() {
        updatePortList(QSerialPortInfo::availablePorts());
        showStatusMessage(tr("Port list refreshed"));
    });
    connect(m_autoSendCheck, &QCheckBox::toggled, this, &SerialAssistant::onAutoSendToggled);
    connect(m_resetCounterBtn, &QPushButton::clicked, this, &SerialAssistant::onResetCounterClicked);
    connect(m_pauseCheck, &QCheckBox::toggled, this, &SerialAssistant::onPauseToggled);
    connect(m_pauseCheck, &QCheckBox::toggled, m_assist, &AssistChannel::setPaused);
    connect(m_showSendCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_showSend = checked;
    });
    connect(m_showSendCheck, &QCheckBox::toggled, m_assist, &AssistChannel::setShowSend);
    connect(m_hexSendCheck, &QCheckBox::toggled, m_assist, &AssistChannel::setHexSend);
    connect(m_addCrc16Check, &QCheckBox::toggled, m_assist, &AssistChannel::setAddCrc);
    connect(m_autoScrollCheck, &QCheckBox::toggled, m_assist, &AssistChannel::setFollowBottom);
    connect(m_lineEndingCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        emit sigLineEnding(m_lineEndingCombo->currentData().toInt());
    });
    connect(this, &SerialAssistant::sigLineEnding, m_assist, &AssistChannel::setLineEnding);
    connect(this, &SerialAssistant::sigSubmitText, m_assist, &AssistChannel::submitText);
    connect(this, &SerialAssistant::sigSubmitBytes, m_assist, &AssistChannel::submitBytes);
    connect(this, &SerialAssistant::sigReceive, m_assist, &AssistChannel::receive);
    connect(this, &SerialAssistant::sigAutoSave, m_assist, &AssistChannel::setAutoSave);
    connect(m_assist, &AssistChannel::bytesReady, this, [this](const QByteArray &data, const QString &, quint16) {
        m_txBytes += static_cast<quint64>(data.size());
        m_txCountLabel->setText(tr("S: %1 B").arg(m_txBytes));
        requestSend(data);
    });
    connect(m_assist, &AssistChannel::autoSaveFailed, this, [this](const QString &path) {
        m_autoSaveCheck->blockSignals(true);
        m_autoSaveCheck->setChecked(false);
        m_autoSaveCheck->blockSignals(false);
        showStatusMessage(tr("Cannot open auto-save file: %1").arg(path));
    });
    connect(m_autoSaveCheck, &QCheckBox::toggled, this, &SerialAssistant::setAutoSaveEnabled);
    connect(m_dtrCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_serial)
            QMetaObject::invokeMethod(m_serial, "setDtr", Qt::QueuedConnection, Q_ARG(bool, enabled));
    });
    connect(m_rtsCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_serial)
            QMetaObject::invokeMethod(m_serial, "setRts", Qt::QueuedConnection, Q_ARG(bool, enabled));
    });
    m_receiveText->setLocal8Bit(true);
    connect(m_hexReceiveCheck, &QCheckBox::toggled, m_receiveText, &FastTextView::setHexDisplay);
    connect(m_timestampCheck, &QCheckBox::toggled, m_receiveText, &FastTextView::setShowTimestamp);
    connect(m_timestampCheck, &QCheckBox::toggled, m_assist, &AssistChannel::setShowTimestamp);
    connect(m_autoWrapCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        m_receiveText->setLineWrap(enabled);
    });

    connect(m_multiAddBtn, &QPushButton::clicked, this, &SerialAssistant::onMultiSendAddRow);
    connect(m_multiDelBtn, &QPushButton::clicked, this, &SerialAssistant::onMultiSendDeleteRow);
    connect(m_multiImportBtn, &QPushButton::clicked, this, QOverload<>::of(&SerialAssistant::onMultiSendImportCsv));
    connect(m_multiExportBtn, &QPushButton::clicked, this, QOverload<>::of(&SerialAssistant::onMultiSendExportCsv));
    connect(m_multiSendBtn, &QPushButton::clicked, this, &SerialAssistant::onMultiSendSelected);

    const QString csvPath = QStringLiteral("./system_control.csv");
    if (!QFile::exists(csvPath)) {
        importCsvFile(QStringLiteral(":/miscfile/system_control.csv"), false);
        exportCsvFile(csvPath, false);
    } else {
        importCsvFile(csvPath, false);
    }

    m_autoWrapCheck->setChecked(true);
    m_receiveText->setLineWrap(true);
}

void SerialAssistant::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}

void SerialAssistant::retranslateUi()
{
    setWindowTitle(tr("Serial Debug Assistant"));
    m_sendText->setPlaceholderText(tr("Enter command to send... (Ctrl+Enter to send)"));
    m_sendBtn->setText(tr("Send"));
    m_clearSendBtn->setText(tr("Clear"));
    m_sendTab->setTabText(0, tr("Single Send"));
    m_multiAddBtn->setText(tr("Add"));
    m_multiDelBtn->setText(tr("Del"));
    m_multiImportBtn->setText(tr("Import"));
    m_multiExportBtn->setText(tr("Export"));
    m_intLabel->setText(tr("Int:"));
    m_multiSendIntervalSpin->setSuffix(tr("ms"));
    m_multiSendBtn->setText(tr("Send"));
    m_multiSendTable->setHorizontalHeaderLabels({QString(), tr("No."), tr("Command"), tr("Note")});
    const QString noTip = tr("Double-click the number to send this row");
    if (QTableWidgetItem *noHeader = m_multiSendTable->horizontalHeaderItem(1))
        noHeader->setToolTip(noTip);
    for (int i = 0; i < m_multiSendTable->rowCount(); ++i) {
        if (QTableWidgetItem *no = m_multiSendTable->item(i, 1))
            no->setToolTip(noTip);
    }
    m_sendTab->setTabText(1, tr("Multi Send"));
    m_sendTab->setTabText(2, tr("Modbus Slave"));
    m_sendTab->setTabText(3, tr("Modbus Master"));

    m_portGroup->setTitle(tr("Port Config"));
    m_portLabel->setText(tr("Port:"));
    m_refreshBtn->setToolTip(tr("Refresh port list"));
    m_baudLabel->setText(tr("Baud:"));
    updateBaudToolTip();
    m_stopLabel->setText(tr("Stop:"));
    m_dataLabel->setText(tr("Data:"));
    m_parityLabel->setText(tr("Parity:"));
    m_flowLabel->setText(tr("Flow:"));
    m_dtrCheck->setText(tr("DTR"));
    m_rtsCheck->setText(tr("RTS"));
    m_autoReconnectCheck->setText(tr("Auto Reconnect"));
    m_openCloseBtn->setText(m_isConnected ? tr("Close Port") : tr("Open Port"));
    updateYmodemButton();

    m_sendGroup->setTitle(tr("Send Settings"));
    m_autoSendCheck->setText(tr("Timed Send"));
    m_intervalLabel->setText(tr("Interval:"));
    m_autoSendIntervalSpin->setSuffix(tr("ms"));
    m_hexSendCheck->setText(tr("Hex Send"));
    m_addCrc16Check->setText(tr("Add CRC16 (Modbus)"));
    m_lineEndLabel->setText(tr("Line End:"));

    m_recvGroup->setTitle(tr("Receive Settings"));
    m_saveLogBtn->setText(tr("Save Log"));
    m_clearReceiveBtn->setText(tr("Clear Recv"));
    m_hexReceiveCheck->setText(tr("Hex Disp"));
    m_timestampCheck->setText(tr("Timestamp"));
    m_autoScrollCheck->setText(tr("Auto Scroll"));
    m_autoWrapCheck->setText(tr("Wrap"));
    m_pauseCheck->setText(tr("Pause Display"));
    m_showSendCheck->setText(tr("Show Send"));
    m_autoSaveCheck->setText(tr("Auto Save"));
    m_autoSaveCheck->setToolTip(tr("Append raw bytes to serial_auto.txt in the log directory"));
    m_resetCounterBtn->setText(tr("Reset Counter"));
    m_rxCountLabel->setText(tr("R: %1 B").arg(m_rxBytes));
    m_txCountLabel->setText(tr("S: %1 B").arg(m_txBytes));
    m_statusLabel->setText(m_isConnected ? tr("● Connected") : tr("● Disconnected"));

    const QString parity[] = {tr("None"), tr("Odd"), tr("Even"), tr("Mark"), tr("Space")};
    for (int i = 0; i < m_parityCombo->count() && i < 5; ++i)
        m_parityCombo->setItemText(i, parity[i]);
    const QString flow[] = {tr("None"), tr("RTS/CTS"), tr("XON/XOFF")};
    for (int i = 0; i < m_flowCombo->count() && i < 3; ++i)
        m_flowCombo->setItemText(i, flow[i]);
    const QString endings[] = {tr("None"), tr("CR"), tr("LF"), tr("CRLF")};
    for (int i = 0; i < m_lineEndingCombo->count() && i < 4; ++i)
        m_lineEndingCombo->setItemText(i, endings[i]);
}

void SerialAssistant::populateBaudRates()
{
    m_baudCombo->setEditable(true);
    // 自己按数值插入。默认策略会把输入文本再追加一条，和已有档重复。
    m_baudCombo->setInsertPolicy(QComboBox::NoInsert);
    for (int baud : builtinBaudRates())
        m_baudCombo->addItem(QString::number(baud), baud);

    if (QLineEdit *edit = m_baudCombo->lineEdit()) {
        edit->setValidator(new QRegularExpressionValidator(
            QRegularExpression(QStringLiteral("\\d{0,8}")), edit));
        connect(edit, &QLineEdit::editingFinished, this, &SerialAssistant::commitBaudEdit);
    }
    connect(m_baudCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SerialAssistant::onBaudIndexChanged);
    selectBaudRate(115200);
    updateBaudToolTip();
}

void SerialAssistant::insertBaudRate(qint32 baud)
{
    if (m_baudCombo->findData(baud) >= 0)
        return;
    int row = 0;
    // 按数值插入，自定义档不堆在列表末尾。
    while (row < m_baudCombo->count() && m_baudCombo->itemData(row).toInt() < baud)
        ++row;
    m_baudCombo->insertItem(row, QString::number(baud), baud);
}

void SerialAssistant::selectBaudRate(qint32 baud)
{
    insertBaudRate(baud);
    const int idx = m_baudCombo->findData(baud);
    if (idx >= 0)
        m_baudCombo->setCurrentIndex(idx);
    m_lastValidBaud = baud;
}

void SerialAssistant::updateBaudToolTip()
{
    m_baudCombo->setToolTip(tr("Type an integer from %1 to %2 to add a custom baud rate")
                                .arg(kMinBaudRate)
                                .arg(kMaxBaudRate));
}

bool SerialAssistant::baudFromText(const QString &text, qint32 *baud) const
{
    bool ok = false;
    const int value = text.trimmed().toInt(&ok);
    // 只拦明显无效的数。芯片和 USB 转串口各自还有上限，打不开时由串口后端报错。
    if (!ok || value < kMinBaudRate || value > kMaxBaudRate)
        return false;
    if (baud)
        *baud = value;
    return true;
}

void SerialAssistant::onBaudIndexChanged(int index)
{
    if (m_baudEditLock || index < 0)
        return;
    qint32 baud = 0;
    // 点列表时输入框还没失焦，先记住这档，后面输入非法才能退回来。
    if (!baudFromText(m_baudCombo->itemText(index), &baud))
        return;
    m_lastValidBaud = baud;
    syncModbus();
}

void SerialAssistant::commitBaudEdit()
{
    // setCurrentIndex 会让输入框再发一次 editingFinished，重入时直接返回。
    // 下拉列表弹出来时输入框也会失焦，这时还没输完，不能当成一次提交。
    if (m_baudEditLock || m_baudCombo->view()->isVisible())
        return;

    qint32 baud = 0;
    if (!baudFromText(m_baudCombo->currentText(), &baud)) {
        showStatusMessage(tr("Baud rate must be an integer from %1 to %2")
                              .arg(kMinBaudRate)
                              .arg(kMaxBaudRate));
        m_baudEditLock = true;
        const int idx = m_baudCombo->findData(m_lastValidBaud);
        if (idx >= 0)
            m_baudCombo->setCurrentIndex(idx);
        else
            m_baudCombo->setEditText(QString::number(m_lastValidBaud));
        m_baudEditLock = false;
        return;
    }

    const bool newlyAdded = !isBuiltinBaudRate(baud) && !m_customBaudRates.contains(baud);
    m_baudEditLock = true;
    selectBaudRate(baud);
    m_baudEditLock = false;
    if (!newlyAdded)
        return;

    m_customBaudRates.append(baud);
    // 自定义档马上落盘。只等析构保存的话，异常退出会把新档丢掉。
    saveSettings();
}

void SerialAssistant::populateDataBits()
{
    m_dataBitsCombo->addItem("5", QSerialPort::Data5);
    m_dataBitsCombo->addItem("6", QSerialPort::Data6);
    m_dataBitsCombo->addItem("7", QSerialPort::Data7);
    m_dataBitsCombo->addItem("8", QSerialPort::Data8);
    m_dataBitsCombo->setCurrentText("8");
}

void SerialAssistant::populateParity()
{
    m_parityCombo->addItem(tr("None"), QSerialPort::NoParity);
    m_parityCombo->addItem(tr("Odd"), QSerialPort::OddParity);
    m_parityCombo->addItem(tr("Even"), QSerialPort::EvenParity);
    m_parityCombo->addItem(tr("Mark"), QSerialPort::MarkParity);
    m_parityCombo->addItem(tr("Space"), QSerialPort::SpaceParity);
}

void SerialAssistant::populateStopBits()
{
    m_stopBitsCombo->addItem("1", QSerialPort::OneStop);
    m_stopBitsCombo->addItem("1.5", QSerialPort::OneAndHalfStop);
    m_stopBitsCombo->addItem("2", QSerialPort::TwoStop);
    m_stopBitsCombo->setCurrentText("1");
}

void SerialAssistant::populateFlowControl()
{
    m_flowCombo->addItem(tr("None"), QSerialPort::NoFlowControl);
    m_flowCombo->addItem(tr("RTS/CTS"), QSerialPort::HardwareControl);
    m_flowCombo->addItem(tr("XON/XOFF"), QSerialPort::SoftwareControl);
}

void SerialAssistant::populateLineEndings()
{
    m_lineEndingCombo->addItem(tr("None"), 0);
    m_lineEndingCombo->addItem(tr("CR"), 1);
    m_lineEndingCombo->addItem(tr("LF"), 2);
    m_lineEndingCombo->addItem(tr("CRLF"), 3);
    m_lineEndingCombo->setCurrentIndex(0);
}

QStringList SerialAssistant::parseCsvLine(const QString &line)
{
    QStringList fields;
    QString currentField;
    bool inQuotes = false;
    int i = 0;
    const int len = line.length();

    while (i < len) {
        const QChar c = line.at(i);

        if (!inQuotes) {
            if (c == ',') {
                fields.append(currentField);
                currentField.clear();
                i++;
            } else if (c == '"') {
                inQuotes = true;
                i++;
            } else {
                currentField.append(c);
                i++;
            }
        } else {
            if (c == '"') {
                if (i + 1 < len && line.at(i + 1) == '"') {
                    // 连续双引号 -> 转义为单个双引号
                    currentField.append('"');
                    i += 2;
                } else {
                    // 闭合引号
                    inQuotes = false;
                    i++;
                }
            } else {
                currentField.append(c);
                i++;
            }
        }
    }
    fields.append(currentField);
    return fields;

}

QString SerialAssistant::csvEscape(const QString &field)
{
    if (field.contains(',') || field.contains('"') || field.contains('\n') || field.contains('\r'))
    {
        QString escaped = field;
        escaped.replace('"', "\"\"");
        return QString("\"%1\"").arg(escaped);
    }
    return field;
}

QString SerialAssistant::selectedPortName() const { return m_portCombo->currentData().toString(); }
qint32 SerialAssistant::selectedBaudRate() const
{
    qint32 baud = 0;
    if (baudFromText(m_baudCombo->currentText(), &baud))
        return baud;
    return m_lastValidBaud;
}
QSerialPort::DataBits SerialAssistant::selectedDataBits() const { return static_cast<QSerialPort::DataBits>(m_dataBitsCombo->currentData().toInt()); }
QSerialPort::Parity SerialAssistant::selectedParity() const { return static_cast<QSerialPort::Parity>(m_parityCombo->currentData().toInt()); }
QSerialPort::StopBits SerialAssistant::selectedStopBits() const { return static_cast<QSerialPort::StopBits>(m_stopBitsCombo->currentData().toInt()); }
QSerialPort::FlowControl SerialAssistant::selectedFlowControl() const { return static_cast<QSerialPort::FlowControl>(m_flowCombo->currentData().toInt()); }
bool SerialAssistant::autoReconnectEnabled() const { return m_autoReconnectCheck->isChecked(); }
int SerialAssistant::reconnectInterval() const { return 3000; }

void SerialAssistant::setConnectionState(bool connected)
{
    m_isConnected = connected;
    m_portCombo->setEnabled(!connected);
    m_refreshBtn->setEnabled(!connected);
    m_baudCombo->setEnabled(!connected);
    m_dataBitsCombo->setEnabled(!connected);
    m_parityCombo->setEnabled(!connected);
    m_stopBitsCombo->setEnabled(!connected);
    m_flowCombo->setEnabled(!connected);
    m_autoReconnectCheck->setEnabled(!connected);
    m_dtrCheck->setEnabled(connected);
    m_rtsCheck->setEnabled(connected);
    m_sendBtn->setEnabled(connected);
    m_multiSendBtn->setEnabled(connected);
    updateYmodemButton();

    if (connected) {
        m_openCloseBtn->setText(tr("Close Port"));
        m_openCloseBtn->setStyleSheet("QPushButton { background-color: #f44336; color: white; font-weight: bold; padding: 3px; border-radius: 2px; } QPushButton:hover { background-color: #E53935; }");
        m_statusLabel->setText(tr("● Connected"));
        m_statusLabel->setStyleSheet("QLabel { color: #4CAF50; font-weight: bold; }");
        m_portInfoLabel->setText(QString("%1 @ %2").arg(m_portCombo->currentData().toString(), m_baudCombo->currentText()));
    } else {
        m_openCloseBtn->setText(tr("Open Port"));
        m_openCloseBtn->setStyleSheet("QPushButton { background-color: #4CAF50; color: white; font-weight: bold; padding: 3px; border-radius: 2px; } QPushButton:hover { background-color: #43A047; }");
        m_statusLabel->setText(tr("● Disconnected"));
        m_statusLabel->setStyleSheet("QLabel { color: #f44336; font-weight: bold; }");
        m_portInfoLabel->setText("");
        m_dtrCheck->setChecked(false);
        m_rtsCheck->setChecked(false);
        if (m_autoSendTimer->isActive()) m_autoSendCheck->setChecked(false);
    }
    syncModbus();
}

void SerialAssistant::syncModbus()
{
    if (!m_modbus || !m_modbusPanel)
        return;
    m_modbus->setEnabled(m_modbusPanel->enabled());
    m_modbus->setUnitId(m_modbusPanel->unitId());
    m_modbus->setReplyDelayMs(m_modbusPanel->delayMs());
    m_modbus->setRegisters(m_modbusPanel->registers());
    m_modbus->setIdleMs(modbusIdleMs());
    m_modbus->setLinkOpen(m_isConnected);
    if (m_masterPanel)
        m_masterPanel->setLinkReady(m_isConnected, tr("Open the port first"));
}

void SerialAssistant::onModbusReply(const QByteArray &adu)
{
    if (!m_isConnected || adu.isEmpty())
        return;
    emit sigSubmitBytes(adu, QString(), 0);
}

int SerialAssistant::modbusIdleMs() const
{
    const int baud = qMax(selectedBaudRate(), 1200);
    const int gap = static_cast<int>((3.5 * 11.0 * 1000.0) / baud) + 4;
    return qBound(4, gap, 40);
}

void SerialAssistant::onIoData(const IoPacket &packet)
{
    // 协议另接了 ioDataReceived。这里仍进接收窗口，传输中的交互也显示。
    if (!m_quietModbusRx)
        appendReceivedData(packet.data);
    emit ioDataReceived(packet);
}

void SerialAssistant::onYmodemBytesOut(const QByteArray &data)
{
    if (data.isEmpty())
        return;
    // 这些字节已经由协议写进串口。这里只计数并上屏。
    m_txBytes += static_cast<quint64>(data.size());
    m_txCountLabel->setText(tr("S: %1 B").arg(m_txBytes));
    if (m_assist)
        m_assist->showSent(data);
}

void SerialAssistant::onMasterFrame(const QByteArray &adu, bool showLog)
{
    Q_UNUSED(showLog)
    m_quietModbusRx = false;
    if (!m_isConnected || adu.isEmpty())
        return;
    emit sigSubmitBytes(adu, QString(), 0);
}

void SerialAssistant::appendReceivedData(const QByteArray &data)
{
    if (data.isEmpty())
        return;

    m_rxBytes += static_cast<quint64>(data.size());
    m_rxCountLabel->setText(tr("R: %1 B").arg(m_rxBytes));
    emit sigReceive(data, QString(), 0);
}

void SerialAssistant::showStatusMessage(const QString &message, int timeout)
{
    Q_UNUSED(timeout)
    m_portInfoLabel->setText(message);
}

void SerialAssistant::updatePortList(const QList<QSerialPortInfo> &ports)
{
    m_portCombo->clear();
    for (const QSerialPortInfo &info : ports) {
        QString portName = info.portName();
        QString description = info.description();
        QString displayText = description.isEmpty() ? portName : QString("%1:%2").arg(portName, description);
        m_portCombo->addItem(displayText, portName);
    }
}

void SerialAssistant::resetCounters()
{
    m_rxBytes = 0;
    m_txBytes = 0;
    m_rxCountLabel->setText(tr("R: %1 B").arg(0));
    m_txCountLabel->setText(tr("S: %1 B").arg(0));
}

QByteArray SerialAssistant::getReceiveText()
{
    return m_receiveText->getData();
}

void SerialAssistant::onOpenCloseClicked()
{
    if (!m_isConnected) {
        // 点打开时输入框可能还没失焦，先把当前文本收成一档再读波特率。
        commitBaudEdit();
        if (m_portCombo->currentData().toString().isEmpty()) {
            QMessageBox::warning(this, tr("Warning"), tr("Please select a serial port first!"));
            return;
        }
        requestOpen();
    } else {
        requestClose();
    }
}

void SerialAssistant::onSendClicked()
{
    QString sendStr = m_sendText->toPlainText();
    if (sendStr.isEmpty()) return;
    emit sigSubmitText(sendStr, QString(), 0);
}

void SerialAssistant::onAutoSendToggled(bool enabled)
{
    if (enabled) {
        if (!m_isConnected) {
            m_autoSendCheck->setChecked(false);
            QMessageBox::warning(this, tr("Warning"), tr("Please open serial port first!"));
            return;
        }
        m_autoSendTimer->start(m_autoSendIntervalSpin->value());
        m_sendBtn->setEnabled(false);
        m_multiSendBtn->setEnabled(false);
    } else {
        m_autoSendTimer->stop();
        m_sendBtn->setEnabled(true);
        m_multiSendBtn->setEnabled(true);
    }
}

void SerialAssistant::onAutoSendTimer()
{
    if (m_sendTab->currentIndex() == 0)
        onSendClicked();
    else if (m_sendTab->currentIndex() == 1)
        onMultiSendSelected();
}

void SerialAssistant::onResetCounterClicked() { resetCounters(); }
void SerialAssistant::onPauseToggled(bool paused) { m_paused = paused; }

bool SerialAssistant::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_sendText && event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent*>(event);
        if ((keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter) &&
            (keyEvent->modifiers() & Qt::ControlModifier)) {
            onSendClicked();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void SerialAssistant::onMultiSendAddRow()
{
    int row = m_multiSendTable->rowCount();
    m_multiSendTable->insertRow(row);

    QTableWidgetItem *check = new QTableWidgetItem();
    check->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    check->setCheckState(Qt::Unchecked); // Default unchecked
    check->setTextAlignment(Qt::AlignCenter);
    m_multiSendTable->setItem(row, 0, check);

    QTableWidgetItem *numItem = new QTableWidgetItem(QString::number(row + 1));
    numItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    numItem->setTextAlignment(Qt::AlignCenter);
    numItem->setToolTip(tr("Double-click the number to send this row"));
    m_multiSendTable->setItem(row, 1, numItem);

    m_multiSendTable->setItem(row, 2, new QTableWidgetItem("")); // Command
    m_multiSendTable->setItem(row, 3, new QTableWidgetItem("")); // Note
}

void SerialAssistant::onMultiSendDeleteRow()
{
    QList<QTableWidgetSelectionRange> ranges = m_multiSendTable->selectedRanges();
    if (ranges.isEmpty()) {
        if (m_multiSendTable->rowCount() > 1) m_multiSendTable->removeRow(m_multiSendTable->rowCount() - 1);
        return;
    }
    QList<int> rowsToDelete;
    for (int i = 0; i < ranges.size(); i++) {
        QTableWidgetSelectionRange range = ranges.at(i);
        for (int r = range.topRow(); r <= range.bottomRow(); r++) rowsToDelete << r;
    }
    std::sort(rowsToDelete.begin(), rowsToDelete.end(), std::greater<int>());
    for (int i = 0; i < rowsToDelete.size(); i++) m_multiSendTable->removeRow(rowsToDelete.at(i));
    for (int i = 0; i < m_multiSendTable->rowCount(); i++) m_multiSendTable->item(i, 1)->setText(QString::number(i + 1));
}

// 标准CSV行解析：正确处理双引号包裹、字段内逗号、转义双引号


void SerialAssistant::onMultiSendImportCsv()
{
    const QString fileName = QFileDialog::getOpenFileName(
        this, tr("Import Commands CSV"), QString(),
        tr("CSV Files (*.csv);;Text Files (*.txt);;All Files (*)"));
    if (!fileName.isEmpty())
        importCsvFile(fileName, true);
}

void SerialAssistant::onMultiSendImportCsv(QString fileName)
{
    importCsvFile(fileName, true);
}

/** 列表导入导出用 UTF-8，避免中文备注乱码。 */
static void setCsvCodec(QTextStream &stream)
{
    if (QTextCodec *codec = QTextCodec::codecForName("GBK"))
        stream.setCodec(codec);
    else
        stream.setCodec("UTF-8");
}

void SerialAssistant::importCsvFile(const QString &fileName, bool interactive)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (interactive)
            QMessageBox::warning(this, tr("Error"), tr("Failed to open file"));
        return;
    }

    QTextStream in(&file);
    setCsvCodec(in);
    m_multiSendTable->setRowCount(0);

    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty())
            continue;

        const QStringList parts = parseCsvLine(line);
        if (m_multiSendTable->rowCount() == 0
            && parts.size() >= 2
            && parts[0].trimmed().compare(QLatin1String("Enabled"), Qt::CaseInsensitive) == 0
            && parts[1].trimmed().compare(QLatin1String("Command"), Qt::CaseInsensitive) == 0) {
            continue;
        }

        onMultiSendAddRow();
        const int row = m_multiSendTable->rowCount() - 1;
        if (parts.size() >= 2) {
            const QString enabled = parts[0].trimmed().toLower();
            const bool checked = (enabled == QLatin1String("true") || enabled == QLatin1String("1"));
            m_multiSendTable->item(row, 0)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
            m_multiSendTable->item(row, 2)->setText(parts[1].trimmed());
            if (parts.size() >= 3 && m_multiSendTable->item(row, 3))
                m_multiSendTable->item(row, 3)->setText(parts[2].trimmed());
        } else {
            m_multiSendTable->item(row, 2)->setText(line);
        }
    }

    file.close();
    showStatusMessage(tr("Imported %1 commands").arg(m_multiSendTable->rowCount()));
}

void SerialAssistant::onMultiSendExportCsv()
{
    const QString fileName = QFileDialog::getSaveFileName(
        this, tr("Export Commands CSV"), QString(),
        tr("CSV Files (*.csv);;All Files (*)"));
    if (!fileName.isEmpty())
        exportCsvFile(fileName, true);
}

void SerialAssistant::onMultiSendExportCsv(QString filename)
{
    exportCsvFile(filename, true);
}

void SerialAssistant::exportCsvFile(const QString &fileName, bool interactive)
{
    QFile file(fileName);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (interactive)
            QMessageBox::warning(this, tr("Error"), tr("Failed to save file"));
        return;
    }

    QTextStream out(&file);
    setCsvCodec(out);
    out << "Enabled,Command,Note\n";
    for (int i = 0; i < m_multiSendTable->rowCount(); ++i) {
        const bool checked = m_multiSendTable->item(i, 0)->checkState() == Qt::Checked;
        const QString cmd = m_multiSendTable->item(i, 2)->text().trimmed();
        const QString note = m_multiSendTable->item(i, 3)
                                 ? m_multiSendTable->item(i, 3)->text().trimmed()
                                 : QString();
        out << (checked ? "1," : "0,")
            << csvEscape(cmd) << ','
            << csvEscape(note) << '\n';
    }
    file.close();
    if (interactive)
        showStatusMessage(tr("Exported %1 commands").arg(m_multiSendTable->rowCount()));
}

void SerialAssistant::onMultiSendSelected()
{
    if (!m_isConnected) return;
    int interval = m_multiSendIntervalSpin->value();
    QStringList commandsToSend;

    for (int i = 0; i < m_multiSendTable->rowCount(); i++) {
        if (m_multiSendTable->item(i, 0)->checkState() == Qt::Checked) {
            QString cmd = m_multiSendTable->item(i, 2)->text();
            if (!cmd.trimmed().isEmpty()) commandsToSend << cmd;
        }
    }
    if (commandsToSend.isEmpty()) {
        showStatusMessage(tr("No checked commands to send"));
        return;
    }

    int delay = 0;
    for (int i = 0; i < commandsToSend.size(); i++) {
        const QString cmd = commandsToSend.at(i);
        QTimer::singleShot(delay, this, [this, cmd]() {
            if (m_isConnected)
                emit sigSubmitText(cmd, QString(), 0);
        });
        delay += interval;
    }
    showStatusMessage(tr("Sending %1 commands...").arg(commandsToSend.size()));
}

void SerialAssistant::onYmodemClicked()
{
    if (!m_isConnected) {
        QMessageBox::warning(this, tr("Warning"), tr("Please open serial port first!"));
        return;
    }
    if (m_ymodemActive && m_ymodem) {
        m_ymodem->requestCancel();
        return;
    }

    YmodemChoiceDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (dialog.choice() == YmodemChoiceDialog::SendChoice) {
        const QString fileName = QFileDialog::getOpenFileName(this,
            tr("Select file for YModem send"),
            QString(),
            tr("Firmware Files (*.bin *.hex *.elf);;All Files (*.*)"));
        if (fileName.isEmpty())
            return;
        startYmodemSend(fileName);
    } else if (dialog.choice() == YmodemChoiceDialog::ReceiveChoice) {
        const QString directory = QFileDialog::getExistingDirectory(this,
            tr("Select directory for YMODEM receive"));
        if (directory.isEmpty())
            return;
        startYmodemReceive(directory);
    }
}

void SerialAssistant::onDoubleSendSelected(int row, int column)
{
    if(1==column){
        if (!m_isConnected) return;

        QString cmd = m_multiSendTable->item(row, column + 1)->text();
        if (cmd.trimmed().isEmpty()) {
            showStatusMessage(tr("No checked commands to send"));
            return;
        }

        QTimer::singleShot(0, this, [this, cmd]() {
            if (m_isConnected)
                emit sigSubmitText(cmd, QString(), 0);
        });

        showStatusMessage(tr("Sending command..."));
    }
}

void SerialAssistant::loadSettings()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("Serial"));
    const QString port = settings.value(QStringLiteral("port")).toString();
    if (!port.isEmpty()) {
        const int idx = m_portCombo->findData(port);
        if (idx >= 0)
            m_portCombo->setCurrentIndex(idx);
    }

    const QVariantList storedCustom = settings.value(QStringLiteral("customBauds")).toList();
    for (const QVariant &value : storedCustom) {
        bool ok = false;
        const int raw = value.toInt(&ok);
        qint32 baud = 0;
        if (!ok || !baudFromText(QString::number(raw), &baud))
            continue;
        if (isBuiltinBaudRate(baud) || m_customBaudRates.contains(baud))
            continue;
        m_customBaudRates.append(baud);
        insertBaudRate(baud);
    }

    qint32 storedBaud = 0;
    // 旧配置只存了当前值。自定义档不在列表里时补上，下次下拉还能看到。
    if (baudFromText(settings.value(QStringLiteral("baud"), 115200).toString(), &storedBaud)) {
        if (!isBuiltinBaudRate(storedBaud) && !m_customBaudRates.contains(storedBaud)) {
            m_customBaudRates.append(storedBaud);
            insertBaudRate(storedBaud);
        }
        selectBaudRate(storedBaud);
    }

    auto restoreCombo = [&settings](QComboBox *combo, const QString &key, const QVariant &fallback) {
        const QVariant stored = settings.value(key, fallback);
        const int idx = combo->findData(stored);
        if (idx >= 0)
            combo->setCurrentIndex(idx);
    };
    restoreCombo(m_dataBitsCombo, QStringLiteral("dataBits"), static_cast<int>(QSerialPort::Data8));
    restoreCombo(m_parityCombo, QStringLiteral("parity"), static_cast<int>(QSerialPort::NoParity));
    restoreCombo(m_stopBitsCombo, QStringLiteral("stopBits"), static_cast<int>(QSerialPort::OneStop));
    restoreCombo(m_flowCombo, QStringLiteral("flow"), static_cast<int>(QSerialPort::NoFlowControl));
    restoreCombo(m_lineEndingCombo, QStringLiteral("lineEnding"), 0);

    m_hexSendCheck->setChecked(settings.value(QStringLiteral("hexSend"), false).toBool());
    m_hexReceiveCheck->setChecked(settings.value(QStringLiteral("hexRecv"), false).toBool());
    m_timestampCheck->setChecked(settings.value(QStringLiteral("timestamp"), false).toBool());
    m_autoWrapCheck->setChecked(settings.value(QStringLiteral("wrap"), true).toBool());
    m_receiveText->setLineWrap(m_autoWrapCheck->isChecked());
    m_autoScrollCheck->setChecked(settings.value(QStringLiteral("autoScroll"), true).toBool());
    m_autoReconnectCheck->setChecked(settings.value(QStringLiteral("autoReconnect"), true).toBool());
    m_addCrc16Check->setChecked(settings.value(QStringLiteral("crc16"), false).toBool());
    m_autoSaveCheck->setChecked(settings.value(QStringLiteral("autoSave"), true).toBool());
    m_showSendCheck->setChecked(settings.value(QStringLiteral("showSend"), true).toBool());
    m_sendText->setPlainText(settings.value(QStringLiteral("sendText")).toString());
    if (m_modbusPanel)
        m_modbusPanel->load(settings);
    if (m_masterPanel)
        m_masterPanel->load(settings);
    settings.endGroup();
}

void SerialAssistant::saveSettings()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("Serial"));
    settings.setValue(QStringLiteral("port"), selectedPortName());
    settings.setValue(QStringLiteral("baud"), selectedBaudRate());
    QVariantList customBauds;
    for (qint32 baud : m_customBaudRates)
        customBauds.append(baud);
    settings.setValue(QStringLiteral("customBauds"), customBauds);
    settings.setValue(QStringLiteral("dataBits"), static_cast<int>(selectedDataBits()));
    settings.setValue(QStringLiteral("parity"), static_cast<int>(selectedParity()));
    settings.setValue(QStringLiteral("stopBits"), static_cast<int>(selectedStopBits()));
    settings.setValue(QStringLiteral("flow"), static_cast<int>(selectedFlowControl()));
    settings.setValue(QStringLiteral("lineEnding"), m_lineEndingCombo->currentData());
    settings.setValue(QStringLiteral("hexSend"), m_hexSendCheck->isChecked());
    settings.setValue(QStringLiteral("hexRecv"), m_hexReceiveCheck->isChecked());
    settings.setValue(QStringLiteral("timestamp"), m_timestampCheck->isChecked());
    settings.setValue(QStringLiteral("wrap"), m_autoWrapCheck->isChecked());
    settings.setValue(QStringLiteral("autoScroll"), m_autoScrollCheck->isChecked());
    settings.setValue(QStringLiteral("autoReconnect"), m_autoReconnectCheck->isChecked());
    settings.setValue(QStringLiteral("crc16"), m_addCrc16Check->isChecked());
    settings.setValue(QStringLiteral("autoSave"), m_autoSaveCheck->isChecked());
    settings.setValue(QStringLiteral("showSend"), m_showSendCheck->isChecked());
    settings.setValue(QStringLiteral("sendText"), m_sendText->toPlainText());
    if (m_modbusPanel)
        m_modbusPanel->save(settings);
    if (m_masterPanel)
        m_masterPanel->save(settings);
    settings.endGroup();
}

void SerialAssistant::setAutoSaveEnabled(bool enabled)
{
    const QString path = QFileInfo(SettingsWidget::logFilePath(QStringLiteral("serial_auto.txt"))).absoluteFilePath();
    emit sigAutoSave(enabled, path);
}

void SerialAssistant::scheduleUiFlush()
{
    if (m_uiFlushTimer && !m_uiFlushTimer->isActive())
        m_uiFlushTimer->start(200);
}

void SerialAssistant::flushUiPending()
{
    if (m_rxCountLabel)
        m_rxCountLabel->setText(tr("R: %1 B").arg(m_rxBytes));
}
