#ifndef NETASSISTWIDGET_H
#define NETASSISTWIDGET_H

#include <QWidget>
#include <QColor>
#include <QVector>
#include "NetCommon.h"
#include "common/IoData.h"
#include "QThread"

class QGroupBox;
class QComboBox;
class QSpinBox;
class QPushButton;
class QCheckBox;
class QPlainTextEdit;
class QFile;
class QLabel;
class QTimer;
class FastTextView;
class AssistChannel;
class ModbusSession;
class ModbusMasterPanel;
class ModbusSlavePanel;
class NetworkWorker;
class QTabWidget;
class QByteArray;

/**
 * 网络页。套接字都在 m_netWorker 所在线程，主窗口不碰连接。
 * 接收区用 common 里的 FastTextView，和串口同一套显示。收 onIoData，发走 IoSource::sendIoData。
 */
class NetAssistWidget : public QWidget
{
    Q_OBJECT
public:
    explicit NetAssistWidget(QWidget *parent = nullptr);  // 建 UI、工作线程、NetworkWorker
    ~NetAssistWidget();                                   // 在网络线程里关掉并 delete NetworkWorker，再停线程

    IoSource *ioSource() const;  // 返回 NetworkWorker，给其它控件收发用

signals:
    void sigOpenNetwork(NetProtocol proto, QString localIp, quint16 localPort);  // 让工作线程 bind/listen
    void sigCloseNetwork();                         // 关掉当前协议的套接字
    void sigTcpConnect(QString remoteIp, quint16 remotePort);  // TCP 客户端去连对端
    void sigTcpDisconnect();                        // TCP 客户端主动断开
    void sigSendData(QByteArray data, QString remoteIp, quint16 remotePort);  // 旧发送口，内部转 sendIoData
    void ioDataReceived(const IoPacket &packet);    // 转发收到的网络包
    void sigSubmitText(const QString &text, const QString &peer, quint16 port);   // 发送框交给收发处理
    void sigSubmitBytes(const QByteArray &data, const QString &peer, quint16 port);  // 现成字节交给收发处理，例如 Modbus
    void sigReceive(const QByteArray &data, const QString &peer, quint16 port);  // 收到的原始字节交给收发处理
    void sigAutoSave(bool enabled, const QString &path);  // 打开或关掉接收自动保存
    void sigLineEnding(int ending);                 // 行尾选项交给收发处理

public slots:
    void onIoData(const IoPacket &packet);          // 统一收包：写入接收窗口并计数
    void slotRecvData(QByteArray data, QString fromIp, quint16 fromPort);  // 兼容旧信号，转成显示
    void slotClientConnected(QString ip, quint16 port);     // TCP 服务端有新客户端
    void slotClientDisconnected(QString ip, quint16 port);  // TCP 服务端客户端离开
    void slotTcpConnected(quint16 localPort);       // TCP 客户端连上，本地端口改成实际值
    void slotTcpDisconnected();                     // TCP 客户端断开，决定是否提示重连
    void slotError(QString errStr);                 // 显示工作线程报的错误
    void slotStateText(QString text);               // 显示 Listening / Connecting 等状态
    void slotClientCount(int count);                // 刷新已连接客户端个数

private slots:
    void onProtocolChanged(int idx);                // 切换 TCP 服务/客户端/UDP，刷新控件
    void onOpenToggled(bool checked);               // 服务端和 UDP 打开或关闭本地端口
    void onConnectClicked();                        // TCP 客户端连接或断开。连接时占用本地端口，断开时放开
    void onClearRecv();                             // 清空接收窗口
    void onSaveLog();                               // 把接收内容存成文件
    void onAutoSendToggled(bool checked);           // 定时发送开关
    void onAutoSendIntervalChanged(int ms);         // 改定时发送间隔
    void onSendClicked();                           // 校验对端后，把发送框交给收发处理
    void onConnectAddrChange(QString ip, quint16 port);  // 服务端新客户端或 UDP 对端写入远程框
    void onRemoteEditFinished();                // 客户端/UDP 远程框失焦后解析并收下这个地址

protected:
    void changeEvent(QEvent *event) override;       // 语言切换时刷新本页文字

private:
    void initUi();                                  // 拼连接区、接收区、发送区
    void retranslateUi();                           // 按当前语言重写本页控件文字
    void initConnect();                             // 把按钮/信号接到槽和 NetworkWorker
    void updateProtocolDependentUi();               // 按协议只留打开或连接，并切换广播和远程框
    void loadSettings();                            // 恢复上次协议、端口、选项
    void saveSettings();                            // 把当前网络页参数写入 QSettings
    QString dataToText(const QByteArray &data);     // 按 HEX/文本把字节变成显示字符串
    void updateCountLabel();                        // 刷新 RX/TX 字节计数
    QString timestampPrefix() const;                // 勾了时间戳才返回 [HH:mm:ss.zzz]
    void appendLog(const QString &text, const QColor &color = Qt::black);  // 状态行：时间戳规则与收发相同
    void setStatus(const QString &english, const QString &color);  // 记下英文源文，再用 tr 显示
    void showClientText(const QString &english, int number = -1);  // 连接数或连接状态
    void setConnectLatched(bool latched);           // true 时连接按钮显示断开
    QString phrase(const QString &english) const;   // 把状态英文源文译成当前语言
    void setAutoSaveEnabled(bool enabled);          // 把自动保存开关和文件路径发给收发处理
    void syncModbus();                              // 把面板上的从站参数交给会话
    void updateModbusLink();                        // TCP 客户端已连接，或服务端已有客户端时才允许收发
    void onModbusReply(const QByteArray &adu);      // 从当前 TCP 连接发出回复。显示发送关掉时不画到窗口
    void onMasterFrame(const QByteArray &adu, bool showLog);  // 发出主站请求。显示发送关掉时不画到窗口

    QLabel *m_protocolLabel = nullptr;   // 协议
    QLabel *m_addressLabel = nullptr;    // 本机地址
    QLabel *m_localPortLabel = nullptr;  // 本地端口
    QLabel *m_remoteLabel = nullptr;     // 远程地址
    QLabel *m_intervalLabel = nullptr;   // 定时发送间隔
    QString m_statusEnglish;             // 状态行的英文源文，切换语言时重译
    QString m_statusColor = QStringLiteral("#f44336");
    QString m_clientEnglish;             // 连接数标签的英文源文
    int m_clientNumber = -1;             // >=0 时按 Clients: %1 填数字
    bool m_showDisconnect = false;       // 连接按钮当前表示断开

    void applyOpenButtonStyle(bool opened);         // 打开按钮的按下/松开样式
    void applyConnectButtonStyle(bool connected);   // 连接按钮的按下/松开样式
    void setLocalEndpointLocked(bool locked);       // 连接或监听期间锁住协议、本地地址和本地端口

    void initNetWork();                             // 创建 NetworkWorker 并移到 workerThread

    bool hasHostInCombo(const RemoteHost &host);    // 对端下拉里是否已有这个地址
    bool addHostAddr(const RemoteHost &host);       // 加入对端下拉，已存在则返回 false
    void removeHostAddr(const RemoteHost &host);    // 从远程框去掉这个地址
    void rememberManualRemotes();                   // 切到服务端前记下客户端/UDP 的远程地址
    void restoreManualRemotes();                    // 离开服务端后把记下的远程地址填回去
    void bindRemoteEditor();                        // 可编辑远程框失焦时收下当前输入
    bool commitCurrentHost();                       // 把编辑框当前内容解析后写入下拉
    bool currentRemote(QString *ip, quint16 *port); // 取出当前要对端的 IP 和端口

    QGroupBox   *m_groupConnection;
    QComboBox   *m_cmbProtocol;
    QComboBox   *m_cmbLocalIp;
    QSpinBox    *m_spinLocalPort;
    QPushButton *m_btnOpen;
//    QComboBox   *m_cmbRemoteIp;
//    QSpinBox    *m_spinRemotePort;
    QComboBox   *m_cmbRemoteAddr;  // 客户端/UDP 可填地址；服务端只列已连接客户端
    QVector<RemoteHost> m_manualRemotes;  // 客户端和 UDP 的远程地址，服务端列表不用它
    bool m_serverRemoteOnly = false;      // 当前远程框是否处在只显示已连接客户端的模式

    QPushButton *m_btnConnect;

    QGroupBox    *m_groupRecvSetting;
    QCheckBox    *m_checkHexRecv;
    QPushButton  *m_btnClearRecv;
    QPushButton  *m_btnSaveLog;
    QLabel       *m_labelRecvCount;
    FastTextView *m_editRecv;
    AssistChannel *m_assist = nullptr;       // 组包、上屏、自动保存。页面只给它发信号

    QGroupBox    *m_groupSendSetting;
    QCheckBox    *m_checkHexSend;
    QCheckBox    *m_checkAutoSend;

    QCheckBox   *m_checkTimestamp;      // 收、发、状态行共用：有则都有，无则都没有
    QCheckBox   *m_checkShowRecvAddr;
    QCheckBox   *m_checkShowSend;       // 是否把发出的内容回显到接收窗口
    QCheckBox   *m_checkShowDirection;  // 是否在收发日志前加 [RX]/[TX]
    QCheckBox   *m_checkAddModbusCrc16;
    QCheckBox   *m_checkPause = nullptr;    // 暂停只停画面，接收仍计数并自动保存
    QCheckBox   *m_checkBroadcastSend;
    QLabel      *m_lineEndLabel = nullptr;  // 文本发送的行尾
    QComboBox   *m_lineEnding = nullptr;    // 无 / CR / LF / CRLF，和串口相同
    QCheckBox   *m_scrollToBottom;
    QCheckBox   *m_checkWrap = nullptr;     // 按窗口宽度折行，和串口的自动换行一样
    QCheckBox   *m_autoSaveCheck = nullptr;  // 勾选后把接收窗口的新内容追加进文件
    bool m_showTimestamp  = false;
    bool m_showRecvAddr   = false;
    bool m_showSend       = true;
    bool m_showDirection  = false;
    bool m_addModbusCrc16 = false;
    bool m_paused         = false;          // 暂停显示
    bool m_broadcastSend  = false;

    QSpinBox     *m_spinAutoSendInterval;
    QPushButton  *m_btnSend;
    QPushButton  *m_btnClearSend;
    QPushButton  *m_btnResetCount;
    QLabel       *m_labelSendCount;
    QPlainTextEdit *m_editSend;
    QTabWidget *m_sendTab = nullptr;             // 发送、从站、主站
    ModbusSlavePanel *m_modbusPanel = nullptr;   // Modbus TCP 从站
    ModbusMasterPanel *m_masterPanel = nullptr;  // Modbus TCP 主站
    ModbusSession *m_modbus = nullptr;           // 挂在网络 IoSource 上的 TCP 从站
    bool m_tcpLinkUp = false;                    // TCP 客户端当前是否已连上
    int m_tcpServerClients = 0;                  // TCP 服务端当前连着的客户端数
    bool modbusLinkReady() const;                // 客户端已连上，或服务端至少有一个客户端
    bool m_quietModbusRx = false;                // 为真时不把这一帧的应答写进接收窗口

    QLabel *m_labelStatus;
    QLabel *m_labelClientCount;

    QTimer  *m_timerAutoSend;
    quint64 m_recvBytes = 0;
    quint64 m_sendBytes = 0;
private:
    NetworkWorker *m_netWorker = nullptr;  // 无 parent，一直活在 workerThread
    QThread workerThread;
    bool m_manualTcpDisconnect = false;    // 用户点断开，不要立刻自动当失败重连
};

#endif // NETASSISTWIDGET_H
