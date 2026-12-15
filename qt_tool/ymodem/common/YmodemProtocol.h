#ifndef YMODEMPROTOCOL_H
#define YMODEMPROTOCOL_H

#include "IoData.h"

#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QString>
#include <QByteArray>
#include <atomic>

class QFile;

/**
 * YMODEM 收发。步骤对齐 Tera Term 的 YSendPacket / YReadPacket。
 * 不持有链路。页面把 onIoData 接到 IoSource::ioDataReceived，把 bytesOut 接到 sendIoData。
 * 协议在本线程里跑，字节缓存用互斥量交给界面线程的槽。
 */
class YmodemProtocol : public QThread
{
    Q_OBJECT
public:
    enum Result {
        Ok = 0,                 // 成功
        RemoteCancel = -1,      // 对端连续两个 CAN
        OutOfSync = -2,         // 块序号跳了
        RetryExceed = -3,       // 同一包超过重试次数
        IdleTimeout = -4,       // 对端已经开口之后，5 秒没有新字节
        LocalAbort = -5,        // 本机取消
        IoError = -6            // 打不开文件或写盘失败
    };

    static const int kResponseTimeoutMs = 3000;  // 等一次应答的时间，毫秒
    static const int kMaxRetry = 10;             // 同一包最多发几次
    static const int kIdleTimeoutMs = 5000;      // 对端沉默多久算超时，毫秒
    static const int kHeaderBytes = 128;         // 文件名包和结束空包的长度
    static const int kDataBytes = 1024;          // 数据包长度

    explicit YmodemProtocol(QObject *parent = nullptr);  // 还没开始传，线程未启动
    ~YmodemProtocol() override;                          // 要求停止并等线程退出

    void startSend(const QString &filePath);       // 发送这一个文件，含结束空包
    void startReceive(const QString &directory);   // 收到的文件写进这个目录，同名覆盖
    void requestCancel();                          // 让协议线程发 CAN CAN CAN 后退出
    int lastResult() const;                        // 最近一次结束码，见 Result

signals:
    void bytesOut(const QByteArray &data);  // 一整包协议字节，由页面接到链路的发送槽
    void fileProgress(const QString &name, qint64 done, qint64 total);  // 当前文件已传字节和总长度，未知总长时 total 为 -1
    void transferFinished(const QString &name, int result, qint64 bytes);  // 结束。bytes 是文件字节数

public slots:
    void onIoData(const IoPacket &packet);  // 链路进来的字节，先放进缓存

protected:
    void run() override;  // 线程入口：按启动时的方向收或发

private:
    enum WaitCode {
        ByteReady = 0,
        ByteTimeout,
        ByteIdle,
        ByteCancel
    };
    enum ReplyCode {
        ReplyAck = 0,    // 0x06
        ReplyNak,        // 0x15
        ReplyC,          // 'C'，对端要 CRC 包
        ReplyCan,        // 连续两个 0x18
        ReplyTimeout,
        ReplyIdle,
        ReplyAbort
    };

    int runSend();     // 发送一个文件，成功返回 Ok
    int runReceive();  // 接收文件，成功返回 Ok
    int finishSend(QFile *file, int code, qint64 sent, bool tellPeer);  // 关掉发送文件。tellPeer 为真时对失败发 CAN
    int waitByte(unsigned char *out, int timeoutMs);  // 从缓存取一字节，超时、空闲或取消时返回对应码
    int readExact(QByteArray *out, int size, int timeoutMs);  // 取满 size 字节，中途失败原样返回等待码
    int waitReply(int timeoutMs, bool acceptAck, bool acceptNak, bool acceptC);  // 等到指定应答，其它字节丢掉
    int sendAndAck(const QByteArray &packet, bool resendOnC = false);  // 发一包并等到 ACK。resendOnC 时第一次 'C' 立刻重发同一包
    int waitForC();                            // 文件名包或 EOT 被确认后，等到对端发来 'C'
    int resultFromReply(int reply) const;      // 把 Reply* 收成 Result，给界面看
    void sendBytes(const QByteArray &data);  // 发出 bytesOut。空数据不发
    void sendByte(unsigned char byte);       // 发一个控制字符
    void sendCancel();                       // 发 CAN CAN CAN
    void flushRx();                          // 丢掉还没解析的接收缓存
    QByteArray makePacket(quint8 seq, const QByteArray &payload, int checkLen);  // SOH/STX + 序号 + 反码 + 数据 + CRC 或校验和
    QByteArray headerPayload(const QString &filePath, qint64 *fileSize);  // 块 0 的 128 或 1024 字节内容
    bool checksumOk(const QByteArray &payload, const QByteArray &check, int checkLen) const;  // 校验数据和包尾是否一致
    static quint16 crcUpdate(quint16 crc, quint8 data);  // XMODEM CRC-16，多项式 0x1021

    QMutex m_mutex;                  // 保护 m_rx 和 m_lastRxMs
    QWaitCondition m_wait;           // 有新字节或被取消时唤醒协议线程
    QByteArray m_rx;                 // 已收到、协议线程还没取走的字节
    std::atomic<bool> m_cancel{false};  // 为真时协议线程尽快退出
    bool m_sending = true;           // 为真走发送，为假走接收
    bool m_idleEnabled = false;      // 为真时，连续 kIdleTimeoutMs 没有新字节算空闲超时
    QString m_filePath;              // 要发送的文件
    QString m_recvDir;               // 接收目录
    QString m_displayName;           // 进度和结束信号里的文件名
    qint64 m_lastRxMs = 0;           // 最近一次收到字节的本地时间，毫秒
    qint64 m_doneBytes = 0;          // 这次实际读出或写入的文件字节
    int m_result = Ok;               // 最近一次结束码
};

#endif // YMODEMPROTOCOL_H
