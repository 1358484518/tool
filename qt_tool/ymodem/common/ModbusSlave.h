#ifndef MODBUSSLAVE_H
#define MODBUSSLAVE_H

#include "IoData.h"

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QObject>
#include <QVector>

class QTimer;

/**
 * 一帧已经拆好的 Modbus 请求。PDU 不含从站地址和 CRC。
 * RTU 的事务号保持 0。TCP 用 MBAP 里的事务号，回复时原样带回。
 */
struct ModbusRequest
{
    quint8 unitId = 0;
    quint16 transactionId = 0;
    QByteArray pdu;
};

/**
 * 字节流和 PDU 之间的转换。不打开串口，也不碰套接字。
 * RTU 按长度和 CRC 切帧，TCP 按 MBAP 长度切帧。
 */
class ModbusParser
{
public:
    enum class Mode { Rtu, Tcp };                 // 串口用 RTU，TCP 客户端用 Modbus TCP

    explicit ModbusParser(Mode mode);              // 选定帧格式，缓冲一开始是空的

    void reset();                                      // 丢掉半帧和待匹配的回显
    void armEcho(const QByteArray &adu);               // RTU 记下刚发出的回复，避免适配器回环再被当成请求
    bool waiting() const;                              // 缓冲里还有没切完的字节
    QVector<ModbusRequest> push(const QByteArray &chunk);  // 喂入新字节，能切出的请求立刻返回
    QVector<ModbusRequest> flushIdle();                // RTU 帧间空隙到了，处理尾部并丢掉残帧
    QByteArray encode(const ModbusRequest &request, const QByteArray &pdu) const;  // 把回复 PDU 装回 RTU 或 TCP

private:
    bool holdEcho();                                   // 缓冲还停在自己发出的回复上时先不解析
    QVector<ModbusRequest> extract();                  // 从缓冲头部取出完整且校验通过的帧

    Mode m_mode;
    QByteArray m_buf;
    QByteArray m_echo;
};

/**
 * 从站寄存器和功能码。03/04 读表，06/16 把写入的值改回表里。
 * 地址不在表里回异常 02，数量不合法回 03，其它功能码回 01。
 */
class ModbusMap
{
public:
    void setUnitId(int unitId);                        // 0 到 255，和收到的地址不一致时不回答
    void setRegisters(const QMap<int, quint16> &registers);  // 键是寄存器地址，值是 16 位数据
    QByteArray replyPdu(quint8 unitId, const QByteArray &pdu, QMap<int, quint16> *written);  // 空表示不该回。written 记下这次写入的地址和值

private:
    QByteArray writeReply(quint8 func, const QByteArray &pdu, QMap<int, quint16> *written);  // 06 回显请求，16 回起始地址和数量，并改表

    int m_unitId = 1;
    QMap<int, quint16> m_registers;
};

/**
 * 挂在一个 IoSource 上的从站。串口和 TCP 只用不同的帧格式。
 * 链路没打开或没启用时不组回复。回复延时到了再通过 replyReady 把整帧交出去。
 */
class ModbusSession : public QObject
{
    Q_OBJECT
public:
    explicit ModbusSession(ModbusParser::Mode mode, QObject *parent = nullptr);  // 从站回复和主站收发都走这一条链路

    void bind(IoSource *source);                       // 改听这条链路的 ioDataReceived
    void setLinkOpen(bool open);                       // 串口已打开，或 TCP 客户端已连上
    void setEnabled(bool enabled);                     // 从站页签上的启用开关
    void setUnitId(int unitId);                        // 本机从站地址，0 到 255
    void setReplyDelayMs(int ms);                      // 收到请求后隔这么久再发回复
    void setIdleMs(int ms);                            // RTU 帧间空隙，TCP 不用
    void setRegisters(const QMap<int, quint16> &registers);  // 从站模拟表，键是地址

    bool masterBusy() const;                           // 主站还有没发完或没等完的一帧
    void readRegisters(int unitId, bool input, int start, int quantity, bool showLog);  // 组一帧读请求。input 为真时读输入寄存器
    void writeRegisters(int unitId, int start, const QVector<quint16> &values, bool showLog);  // 一个值用 06，多个值用 16

signals:
    void replyReady(const QByteArray &adu);            // 从站回复，由页面发出并显示
    void masterReady(const QByteArray &adu, bool showLog);  // 主站请求。showLog 为假时不改主站状态行
    void masterDone(bool isRead, bool ok, const QString &reason, int start, const QVector<quint16> &values);  // 主站这一帧的结果。reason 是英文源文
    void slaveWritten(const QMap<int, quint16> &values);  // 从站被写后，地址和对应的新值

private slots:
    void onData(const IoPacket &packet);               // 收到字节：从站切请求，主站等应答
    void onIdle();                                     // RTU 帧间空隙到了，把剩下的请求处理掉
    void onReply();                                    // 从站回复延时到了，发出队列里的下一帧
    void onMasterTimeout();                            // 主站等了 1 秒还没有应答

private:
    /** 主站排队中的一帧。读请求不带 payload，写请求带着要写的值。 */
    struct MasterJob
    {
        quint8 unitId = 0;
        quint8 func = 0;
        int start = 0;
        int quantity = 0;
        QByteArray pdu;
        QByteArray adu;
        QVector<quint16> payload;          // 这次写出去的值，读的时候留空
        bool isRead = false;
        bool showLog = true;
    };

    void accept(const QVector<ModbusRequest> &requests);  // 从站按寄存器表组回复并排队
    void stopSlaveQueue();                             // 停掉还没发出的从站回复
    void enqueueMaster(const MasterJob &job);          // 主站请求入队，空闲就立刻发
    void pumpMaster();                                 // 发出队首请求，并开始等应答
    void takeMasterBytes(const QByteArray &chunk);     // 把新到的字节拼进主站应答
    bool pullMasterFrame(QByteArray *pdu);             // 切出一帧对得上的应答 PDU
    void finishMaster(bool ok, const QString &reason, const QVector<quint16> &values);  // 结束这一帧并通知界面
    void dropMasterEcho();                             // RTU 去掉适配器回环回来的请求本身

    ModbusParser m_parser;
    ModbusMap m_map;
    IoSource *m_source = nullptr;
    QTimer *m_idleTimer = nullptr;
    QTimer *m_replyTimer = nullptr;
    QList<QByteArray> m_queue;
    QList<MasterJob> m_masterQueue;
    MasterJob m_masterJob;
    QByteArray m_masterBuf;
    QTimer *m_masterTimer = nullptr;
    bool m_masterWait = false;
    quint16 m_transactionId = 0;
    bool m_enabled = false;
    bool m_linkOpen = false;
    int m_delayMs = 10;
    int m_idleMs = 15;
    ModbusParser::Mode m_mode;
};

#endif // MODBUSSLAVE_H
