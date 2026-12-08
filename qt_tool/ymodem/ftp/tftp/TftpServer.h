#pragma once

#include "TftpProtocol.h"

#include <QHash>
#include <QObject>

class QUdpSocket;

namespace TftpQt {

class TftpServer : public QObject {
    Q_OBJECT

public:
    struct Settings {  // 监听参数
        quint16 port = 69;                 // 监听端口
        QString root;                      // 文件根目录
        int timeoutSec = 5;                // 会话等一包的超时，秒
        int maxRetries = 5;                // 同一包最多重发次数
        bool allowBlockSize = true;        // 是否接受 blksize 选项
        int maxBlockSize = EthernetBlockSize;  // 允许的最大块，字节
        bool allowTimeout = true;          // 是否接受 timeout 选项
        bool allowTransferSize = true;     // 是否接受 tsize 选项
    };

    explicit TftpServer(QObject *parent = nullptr);  // 建监听套接字
    ~TftpServer() override;                          // 停掉监听和全部会话

    bool isRunning() const;                // 是否已在监听
    quint16 port() const;                  // 实际绑上的端口
    int sessionCount() const;              // 当前会话数

    bool start(const Settings &settings, QString *errorMessage);  // 绑定并开始收请求
    void stop();                           // 关掉监听和全部会话

signals:
    void logMessage(const QString &message);  // 给人看的一行日志
    void sessionCountChanged(int count);      // 会话数变化

private slots:
    void onReadyRead();  // 监听套接字有数据报

private:
    class Session;       // 一次上传或下载
    friend class Session;

    void takeRequest(const QByteArray &datagram, const QHostAddress &sender, quint16 senderPort);  // 新的读或写请求
    void sendError(const QHostAddress &sender, quint16 senderPort, quint16 code, const QByteArray &message);  // 直接回错误，不建会话
    void forgetSession(Session *session);  // 会话结束，从表里拿掉

    Settings settings;                     // 当前监听参数
    QUdpSocket *listenSocket = nullptr;    // 只收新请求
    quint16 boundPort = 0;                 // 实际端口
    bool running = false;                  // 是否已监听
    QHash<QString, Session *> sessions;    // 按对端地址和端口找会话
};

} // namespace TftpQt
