#pragma once

#include "TftpProtocol.h"

#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QHostInfo>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>

namespace TftpQt {

class TftpClient : public QObject {
    Q_OBJECT

public:
    struct Request {  // 一次上传或下载
        QString host;
        quint16 port = 69;             // 对端端口
        QString remoteFile;
        QString localFile;
        bool download = true;          // 真为下载，假为上传
        int timeoutSec = 5;            // 等一包的超时，秒
        int maxRetries = 5;            // 同一包最多重发次数
        int blockSize = 0;             // 0 表示不协商块大小
        bool timeoutOption = false;    // 是否带 timeout 选项
        bool transferSizeOption = false;  // 是否带 tsize 选项
    };

    explicit TftpClient(QObject *parent = nullptr);  // 建套接字和超时定时器

    bool isActive() const;                 // 是否正在传
    void start(const Request &request);    // 校验后开始这一次传输
    void cancel();                         // 停掉当前传输

    int negotiatedBlockSize() const;       // 协商后的块大小，字节
    int negotiatedTimeout() const;         // 协商后的超时，秒
    qint64 announcedSize() const;          // 对端宣布的文件大小，未知为 -1

signals:
    void logMessage(const QString &message);  // 给人看的一行日志
    void progress(qint64 transferred, qint64 total);  // 已传字节和总字节
    void finished(bool success, const QString &message);  // 成功或失败

private slots:
    void onLookup(const QHostInfo &info);  // 域名解析完成

private:
    enum class Phase {  // 传输阶段
        Idle,
        Resolving,
        WaitFirst,
        Recv,
        Send,
        Dally
    };

    void beginTransfer();  // 地址已有，发出读或写请求
    void onReadyRead();    // 套接字有数据报
    void onTimeout();      // 这一包超时，决定重发或失败
    void handlePacket(const QByteArray &datagram, const QHostAddress &sender, quint16 senderPort);  // 按阶段分发一包
    void handleFirst(const struct Packet &packet, quint16 senderPort);  // 第一包，记下对端端口
    void handleReceive(const struct Packet &packet);  // 下载方向的数据包
    void handleSend(const struct Packet &packet);     // 上传方向的确认包
    bool applyOack(const struct Packet &packet, QString *errorMessage);  // 接受对端选项
    bool transmit(const QByteArray &datagram);  // 发到已记下的对端
    void sendNextData();   // 发出下一块
    void enterDally();     // 最后一包后再等一会，丢掉迟到的重发
    void succeed(const QString &message);  // 结束并报成功
    void fail(const QString &message);     // 结束并报失败
    void reportProgress();  // 发出当前进度
    QString validate(const Request &request) const;  // 参数不合法时返回原因

    Request request;                       // 这一次的参数
    Phase phase = Phase::Idle;             // 当前阶段
    bool active = false;                   // 传输还没结束
    bool discardLocalOnFail = false;       // 失败时删掉未下完的本地文件
    bool waitingAck0 = false;              // 上传时还在等第 0 块确认
    bool sentData = false;                 // 已经发出过数据包
    bool shortSent = false;                // 已经发出短块，表示文件结束
    bool peerPortKnown = false;            // 已从第一包记下对端端口
    int lookupId = -1;                     // 进行中的域名查询
    int timeoutSec = 5;                    // 当前超时，秒
    int maxRetries = 5;                    // 当前重发上限
    int attempt = 0;                       // 这一包已经重发的次数
    int blockSize = DefaultBlockSize;      // 当前块大小，字节
    int txCount = 0;                       // 发出的包数
    int rxCount = 0;                       // 收到的包数
    quint16 peerPort = 0;                  // 对端端口
    quint16 lastBlock = 0;                 // 最近确认或发出的块号
    quint16 expectBlock = 1;               // 下载时期望的下一块
    qint64 bytesTransferred = 0;           // 已传字节
    qint64 totalSize = -1;                 // 总字节，未知为 -1
    QHostAddress peer;                     // 对端地址
    QByteArray lastPacket;                 // 超时后重发的上一包
    QFile file;                            // 本地文件
    QUdpSocket *socket = nullptr;          // 这次传输的套接字
    QTimer timer;                          // 等包超时
    QElapsedTimer elapsed;                 // 这一次已经花了多久
};

} // namespace TftpQt
