#include "YmodemProtocol.h"

#include <QDateTime>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <cstring>

namespace {

const unsigned char kSoh = 0x01;   // 128 字节块
const unsigned char kStx = 0x02;   // 1024 字节块
const unsigned char kEot = 0x04;   // 一个文件的数据结束
const unsigned char kAck = 0x06;
const unsigned char kNak = 0x15;
const unsigned char kCan = 0x18;
const unsigned char kC = 'C';      // 接收方要求 CRC
const unsigned char kPad = 0x1A;   // 数据包不满一块时的填充

bool payloadIsZero(const QByteArray &payload)  // 结束空包：块内全部是 0
{
    for (int i = 0; i < payload.size(); ++i) {
        if (payload.at(i) != 0)
            return false;
    }
    return true;
}

#if 0
// 调试打印。Tera Term 收发已对过，先关掉，需要时再打开这一段。
/** 调试打印用。短包全部打出，长包只留头尾，避免整份文件刷进日志。 */
QString yHex(const QByteArray &data, int maxBytes = 32)
{
    if (data.size() <= maxBytes)
        return QString::fromLatin1(data.toHex(' '));
    const int head = maxBytes / 2;
    const int tail = maxBytes - head;
    return QString::fromLatin1(data.left(head).toHex(' '))
            + QStringLiteral(" ... ")
            + QString::fromLatin1(data.right(tail).toHex(' '));
}

/** 调试打印用。把协议控制字节写成 SOH、ACK 这种名字。 */
QString yMark(unsigned char byte)
{
    switch (byte) {
    case kSoh: return QStringLiteral("SOH");
    case kStx: return QStringLiteral("STX");
    case kEot: return QStringLiteral("EOT");
    case kAck: return QStringLiteral("ACK");
    case kNak: return QStringLiteral("NAK");
    case kCan: return QStringLiteral("CAN");
    case kC: return QStringLiteral("C");
    default:
        return QStringLiteral("0x%1").arg(byte, 2, 16, QLatin1Char('0'));
    }
}

/** 调试打印用。结束码对应的中文，数字和 YmodemProtocol::Result 一致。 */
QString yResultText(int code)
{
    switch (code) {
    case YmodemProtocol::Ok: return QStringLiteral("成功");
    case YmodemProtocol::RemoteCancel: return QStringLiteral("对端取消");
    case YmodemProtocol::OutOfSync: return QStringLiteral("序号跳变");
    case YmodemProtocol::RetryExceed: return QStringLiteral("重试超限");
    case YmodemProtocol::IdleTimeout: return QStringLiteral("空闲超时");
    case YmodemProtocol::LocalAbort: return QStringLiteral("本机取消");
    case YmodemProtocol::IoError: return QStringLiteral("文件错误");
    default: return QStringLiteral("未知");
    }
}

/** 调试打印用。应答码顺序和 YmodemProtocol 里的 ReplyAck 到 ReplyAbort 一致。 */
QString yReplyText(int reply)
{
    switch (reply) {
    case 0: return QStringLiteral("ACK");
    case 1: return QStringLiteral("NAK");
    case 2: return QStringLiteral("C");
    case 3: return QStringLiteral("CAN");
    case 4: return QStringLiteral("超时");
    case 5: return QStringLiteral("空闲超时");
    case 6: return QStringLiteral("本机取消");
    default: return QStringLiteral("未知%1").arg(reply);
    }
}
#endif

} // namespace

quint16 YmodemProtocol::crcUpdate(quint16 crc, quint8 data)
{
    crc = crc ^ (quint16(data) << 8);
    for (int i = 0; i < 8; ++i) {
        if (crc & 0x8000)
            crc = (crc << 1) ^ 0x1021;
        else
            crc <<= 1;
    }
    return crc;
}

YmodemProtocol::YmodemProtocol(QObject *parent)
    : QThread(parent)
{
}

YmodemProtocol::~YmodemProtocol()
{
    requestCancel();
    wait();
}

void YmodemProtocol::startSend(const QString &filePath)
{
    if (isRunning())
        return;
    m_filePath = filePath;
    m_recvDir.clear();
    m_sending = true;
    m_cancel.store(false);
    m_result = Ok;
    m_displayName = QFileInfo(filePath).fileName();
    {
        QMutexLocker locker(&m_mutex);
        m_rx.clear();
        m_lastRxMs = QDateTime::currentMSecsSinceEpoch();
    }
    // 发送从一开始就等对端的 'C'。一直没有字节，按空闲超时结束。
    m_idleEnabled = true;
#if 0
    qDebug().noquote() << QStringLiteral("YMODEM 发送开始 文件=%1").arg(m_displayName);
#endif
    start();
}

void YmodemProtocol::startReceive(const QString &directory)
{
    if (isRunning())
        return;
    m_recvDir = directory;
    m_filePath.clear();
    m_sending = false;
    m_cancel.store(false);
    m_result = Ok;
    m_displayName.clear();
    {
        QMutexLocker locker(&m_mutex);
        m_rx.clear();
        m_lastRxMs = QDateTime::currentMSecsSinceEpoch();
    }
    // 接收方先周期发 'C'。对方可能过几秒才开始发文件名包，这段沉默不算空闲超时。
    m_idleEnabled = false;
#if 0
    qDebug().noquote() << QStringLiteral("YMODEM 接收开始 目录=%1").arg(directory);
#endif
    start();
}

void YmodemProtocol::requestCancel()
{
    m_cancel.store(true);
    m_wait.wakeAll();
}

int YmodemProtocol::lastResult() const
{
    return m_result;
}

void YmodemProtocol::onIoData(const IoPacket &packet)
{
    if (packet.data.isEmpty())
        return;
    {
        QMutexLocker locker(&m_mutex);
        m_rx.append(packet.data);
        m_lastRxMs = QDateTime::currentMSecsSinceEpoch();
        m_wait.wakeAll();
    }
    // 先唤醒协议线程再打印，避免日志拖住已经到达的字节。
#if 0
    qDebug().noquote() << QStringLiteral("YMODEM 收到 %1 字节 %2")
                              .arg(packet.data.size())
                              .arg(yHex(packet.data));
#endif
}

void YmodemProtocol::run()
{
    // 收发函数里不再发结束信号，避免界面收到两次。
    m_doneBytes = 0;
    m_result = m_sending ? runSend() : runReceive();
#if 0
    qDebug().noquote() << QStringLiteral("YMODEM 结束 %1 结果=%2 %3 字节=%4 文件=%5")
                              .arg(m_sending ? QStringLiteral("发送") : QStringLiteral("接收"))
                              .arg(m_result)
                              .arg(yResultText(m_result))
                              .arg(m_doneBytes)
                              .arg(m_displayName);
#endif
    emit transferFinished(m_displayName, m_result, m_doneBytes);
}

void YmodemProtocol::sendBytes(const QByteArray &data)
{
    if (data.isEmpty())
        return;
    emit bytesOut(data);
#if 0
    QString kind;
    if (data.size() == 1)
        kind = yMark(static_cast<unsigned char>(data.at(0)));
    else if (data.size() == 3 && static_cast<unsigned char>(data.at(0)) == kCan)
        kind = QStringLiteral("CAN CAN CAN");
    else if (data.size() >= 3)
        kind = QStringLiteral("%1 seq=%2").arg(yMark(static_cast<unsigned char>(data.at(0)))).arg(static_cast<quint8>(data.at(1)));
    qDebug().noquote() << QStringLiteral("YMODEM 发出 %1 字节 %2 %3")
                              .arg(data.size())
                              .arg(kind)
                              .arg(yHex(data));
#endif
}

void YmodemProtocol::sendByte(unsigned char byte)
{
    sendBytes(QByteArray(1, char(byte)));
}

void YmodemProtocol::sendCancel()
{
    // 三个 CAN 告诉对端这次传输作废。一次写出，避免拆成三次信号。
    sendBytes(QByteArray(3, char(kCan)));
}

void YmodemProtocol::flushRx()
{
    QByteArray dropped;
    {
        QMutexLocker locker(&m_mutex);
        dropped.swap(m_rx);
    }
#if 0
    if (!dropped.isEmpty()) {
        qDebug().noquote() << QStringLiteral("YMODEM 清缓存 丢掉 %1 字节 %2")
                                  .arg(dropped.size())
                                  .arg(yHex(dropped, 64));
    }
#else
    Q_UNUSED(dropped);
#endif
}

int YmodemProtocol::waitByte(unsigned char *out, int timeoutMs)
{
    if (timeoutMs < 0)
        timeoutMs = 0;
    QElapsedTimer timer;
    timer.start();
    QMutexLocker locker(&m_mutex);
    while (!m_cancel.load()) {
        if (!m_rx.isEmpty()) {
            *out = static_cast<unsigned char>(m_rx.at(0));
            m_rx.remove(0, 1);
            return ByteReady;
        }
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_idleEnabled && m_lastRxMs > 0 && now - m_lastRxMs >= kIdleTimeoutMs)
            return ByteIdle;
        const int left = timeoutMs - static_cast<int>(timer.elapsed());
        if (left <= 0)
            return ByteTimeout;
        m_wait.wait(&m_mutex, static_cast<unsigned long>(left));
    }
    return ByteCancel;
}

int YmodemProtocol::readExact(QByteArray *out, int size, int timeoutMs)
{
    out->clear();
    QElapsedTimer timer;
    timer.start();
    while (out->size() < size) {
        const int left = timeoutMs - static_cast<int>(timer.elapsed());
        if (left <= 0)
            return ByteTimeout;
        unsigned char byte = 0;
        const int code = waitByte(&byte, left);
        if (code != ByteReady)
            return code;
        out->append(char(byte));
    }
    return ByteReady;
}

int YmodemProtocol::waitReply(int timeoutMs, bool acceptAck, bool acceptNak, bool acceptC)
{
    unsigned char previous = 0;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        const int left = timeoutMs - static_cast<int>(timer.elapsed());
        unsigned char byte = 0;
        const int code = waitByte(&byte, left);
        if (code == ByteTimeout)
            return ReplyTimeout;
        if (code == ByteIdle)
            return ReplyIdle;
        if (code == ByteCancel)
            return ReplyAbort;
        // 连续两个 CAN 才算对端取消。中间夹了别的字节就重新数。
        if (byte == kCan) {
            if (previous == kCan)
                return ReplyCan;
            previous = kCan;
            continue;
        }
        previous = 0;
        if (byte == kAck && acceptAck)
            return ReplyAck;
        if (byte == kNak && acceptNak)
            return ReplyNak;
        if (byte == kC && acceptC)
            return ReplyC;
    }
    return ReplyTimeout;
}

QByteArray YmodemProtocol::makePacket(quint8 seq, const QByteArray &payload, int checkLen)
{
    QByteArray packet;
    packet.reserve(3 + payload.size() + checkLen);
    // 128 字节用 SOH，1024 字节用 STX。文件名包默认 128。
    packet.append(char(payload.size() == kDataBytes ? kStx : kSoh));
    packet.append(char(seq));
    packet.append(char(static_cast<unsigned char>(~seq)));
    packet.append(payload);
    if (checkLen == 2) {
        quint16 crc = 0;
        for (int i = 0; i < payload.size(); ++i)
            crc = crcUpdate(crc, static_cast<quint8>(payload.at(i)));
        packet.append(char((crc >> 8) & 0xFF));
        packet.append(char(crc & 0xFF));
    } else {
        quint8 sum = 0;
        for (int i = 0; i < payload.size(); ++i)
            sum = static_cast<quint8>(sum + static_cast<quint8>(payload.at(i)));
        packet.append(char(sum));
    }
    return packet;
}

bool YmodemProtocol::checksumOk(const QByteArray &payload, const QByteArray &check, int checkLen) const
{
    if (check.size() < checkLen)
        return false;
    if (checkLen == 2) {
        quint16 crc = 0;
        for (int i = 0; i < payload.size(); ++i)
            crc = crcUpdate(crc, static_cast<quint8>(payload.at(i)));
        const quint16 got = (quint16(static_cast<quint8>(check.at(0))) << 8)
                | static_cast<quint8>(check.at(1));
        return crc == got;
    }
    quint8 sum = 0;
    for (int i = 0; i < payload.size(); ++i)
        sum = static_cast<quint8>(sum + static_cast<quint8>(payload.at(i)));
    return sum == static_cast<quint8>(check.at(0));
}

QByteArray YmodemProtocol::headerPayload(const QString &filePath, qint64 *fileSize)
{
    const QFileInfo info(filePath);
    *fileSize = info.size();
    const QByteArray name = info.fileName().toLocal8Bit();
    // 块 0：文件名\0十进制长度 八进制修改时间 八进制权限。权限 0100644 与 Tera Term 的常规文件一致。
    QByteArray meta = name;
    meta.append('\0');
    meta.append(QByteArray::number(*fileSize));
    meta.append(' ');
    meta.append(QByteArray::number(info.lastModified().toSecsSinceEpoch(), 8));
    meta.append(' ');
    meta.append(QByteArray::number(qlonglong(0100644), 8));

    int block = kHeaderBytes;
    if (meta.size() > kHeaderBytes)
        block = kDataBytes;
    QByteArray payload(block, '\0');
    const int copy = qMin(meta.size(), block);
    memcpy(payload.data(), meta.constData(), static_cast<size_t>(copy));
    return payload;
}

int YmodemProtocol::sendAndAck(const QByteArray &packet, bool resendOnC)
{
    int last = ReplyTimeout;
    // 连续的 'C' 只触发一次重发。启动器大约 100 毫秒发一个，逐个重发会把 10 次用完。
    bool skipC = false;
    for (int attempt = 0; attempt < kMaxRetry; ++attempt) {
        if (m_cancel.load())
            return ReplyAbort;
        sendBytes(packet);
        last = waitReply(kResponseTimeoutMs, true, true, resendOnC && !skipC);
        if (last == ReplyAck)
            return ReplyAck;
        if (resendOnC && last == ReplyC) {
            skipC = true;
            continue;
        }
        if (last == ReplyNak || last == ReplyTimeout) {
            skipC = false;
            continue;
        }
        return last;
    }
    return last == ReplyNak || last == ReplyC ? ReplyTimeout : last;
}

int YmodemProtocol::waitForC()
{
    int last = ReplyTimeout;
    for (int attempt = 0; attempt < kMaxRetry; ++attempt) {
        if (m_cancel.load())
            return ReplyAbort;
        // 文件名包的 ACK 之后必须再见到 'C' 才发数据。NAK 只表示继续等，不开始数据包。
        last = waitReply(kResponseTimeoutMs, false, true, true);
        if (last == ReplyC)
            return ReplyC;
        if (last == ReplyNak || last == ReplyTimeout)
            continue;
        return last;
    }
    return last == ReplyNak ? ReplyTimeout : last;
}

int YmodemProtocol::resultFromReply(int reply) const
{
    if (reply == ReplyIdle)
        return IdleTimeout;
    if (reply == ReplyCan)
        return RemoteCancel;
    if (reply == ReplyAbort)
        return LocalAbort;
    return RetryExceed;
}

int YmodemProtocol::finishSend(QFile *file, int code, qint64 sent, bool tellPeer)
{
    if (file->isOpen())
        file->close();
    if (tellPeer && code != Ok && code != RemoteCancel)
        sendCancel();
    m_doneBytes = sent;
    #if 0
    qDebug().noquote() << QStringLiteral("YMODEM 发送收尾 结果=%1 %2 已发=%3")
                              .arg(code)
                              .arg(yResultText(code))
                              .arg(sent);
    #endif
    return code;
}

int YmodemProtocol::runSend()
{
    QFile file(m_filePath);
    if (!file.open(QIODevice::ReadOnly))
        return finishSend(&file, IoError, 0, false);

    int checkLen = 2;
    bool handshook = false;
    unsigned char previousCan = 0;
    for (int attempt = 0; attempt < kMaxRetry && !handshook; ++attempt) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < kResponseTimeoutMs) {
            unsigned char byte = 0;
            const int left = kResponseTimeoutMs - static_cast<int>(timer.elapsed());
            const int waited = waitByte(&byte, left);
            if (waited == ByteIdle)
                return finishSend(&file, IdleTimeout, 0, false);
            if (waited == ByteCancel)
                return finishSend(&file, LocalAbort, 0, true);
            if (waited == ByteTimeout)
                break;
            if (byte == kCan) {
                if (previousCan == kCan)
                    return finishSend(&file, RemoteCancel, 0, false);
                previousCan = kCan;
                continue;
            }
            previousCan = 0;
            if (byte == kC) {
                checkLen = 2;
                handshook = true;
                #if 0
                qDebug().noquote() << QStringLiteral("YMODEM 发送 握手收到 C，使用 CRC");
                #endif
                break;
            }
            if (byte == kNak) {
                // 这个启动器先发 NAK 再发 'C'。Tera Term 的 YMODEM 这里仍用 CRC。
#if 0
                checkLen = 1;
#endif
                handshook = true;
                #if 0
                qDebug().noquote() << QStringLiteral("YMODEM 发送 握手收到 NAK，使用校验和");
                #endif
                break;
            }
        }
    }
    if (!handshook)
        return finishSend(&file, RetryExceed, 0, true);

    qint64 fileSize = 0;
    const QByteArray header = headerPayload(m_filePath, &fileSize);
    if (header.size() != kHeaderBytes && header.size() != kDataBytes)
        return finishSend(&file, IoError, 0, true);
    emit fileProgress(m_displayName, 0, fileSize);

    int reply = sendAndAck(makePacket(0, header, checkLen), true);
    if (reply != ReplyAck) {
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 发送 文件名包失败 应答=%1").arg(yReplyText(reply));
        #endif
        return finishSend(&file, resultFromReply(reply), 0, true);
    }
    #if 0
    qDebug().noquote() << QStringLiteral("YMODEM 发送 文件名包已 ACK，等待第二个 C");
    #endif
    reply = waitForC();
    if (reply != ReplyC) {
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 发送 没等到第二个 C 应答=%1").arg(yReplyText(reply));
        #endif
        return finishSend(&file, resultFromReply(reply), 0, true);
    }
    #if 0
    qDebug().noquote() << QStringLiteral("YMODEM 发送 收到第二个 C，开始数据");
    #endif

    quint8 seq = 1;
    qint64 sent = 0;
    while (!m_cancel.load()) {
        const QByteArray chunk = file.read(kDataBytes);
        if (chunk.isEmpty()) {
            if (file.error() != QFile::NoError)
                return finishSend(&file, IoError, sent, true);
            break;
        }
        QByteArray payload(kDataBytes, char(kPad));
        memcpy(payload.data(), chunk.constData(), static_cast<size_t>(chunk.size()));
        reply = sendAndAck(makePacket(seq, payload, checkLen));
        if (reply != ReplyAck) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 发送 数据包失败 seq=%1 应答=%2 已发=%3")
                                      .arg(seq)
                                      .arg(yReplyText(reply))
                                      .arg(sent);
            #endif
            return finishSend(&file, resultFromReply(reply), sent, true);
        }
        sent += chunk.size();
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 发送 数据 seq=%1 已发=%2/%3")
                                  .arg(seq)
                                  .arg(sent)
                                  .arg(fileSize);
        #endif
        emit fileProgress(m_displayName, sent, fileSize);
        seq = static_cast<quint8>(seq + 1);
    }
    if (m_cancel.load())
        return finishSend(&file, LocalAbort, sent, true);
    file.close();

    // 第一个 EOT 得到 ACK 就结束这个文件。NAK 或超时再发一次 EOT。
    bool eotAck = false;
    for (int attempt = 0; attempt < kMaxRetry && !eotAck; ++attempt) {
        if (m_cancel.load())
            return finishSend(&file, LocalAbort, sent, true);
        sendByte(kEot);
        reply = waitReply(kResponseTimeoutMs, true, true, false);
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 发送 EOT 第%1次 应答=%2")
                                  .arg(attempt + 1)
                                  .arg(yReplyText(reply));
        #endif
        if (reply == ReplyAck)
            eotAck = true;
        else if (reply == ReplyNak || reply == ReplyTimeout)
            continue;
        else
            return finishSend(&file, resultFromReply(reply), sent, reply != ReplyCan);
    }
    if (!eotAck)
        return finishSend(&file, RetryExceed, sent, true);
    reply = waitForC();
    if (reply != ReplyC) {
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 发送 EOT 之后没等到 C 应答=%1").arg(yReplyText(reply));
        #endif
        return finishSend(&file, resultFromReply(reply), sent, true);
    }
    #if 0
    qDebug().noquote() << QStringLiteral("YMODEM 发送 收到结束用的 C，发全 0 包");
    #endif

    const QByteArray empty(kHeaderBytes, '\0');
    reply = sendAndAck(makePacket(0, empty, checkLen));
    if (reply != ReplyAck) {
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 发送 全 0 结束包失败 应答=%1").arg(yReplyText(reply));
        #endif
        return finishSend(&file, resultFromReply(reply), sent, true);
    }
    return finishSend(&file, Ok, sent, false);
}

int YmodemProtocol::runReceive()
{
    // PhaseFile：发 'C'，等文件名包或全 0 结束包。
    // PhaseData：文件已打开，等数据包或第一个 EOT，超时回 NAK。
    // PhaseEot：第一个 EOT 已 NAK，等第二个 EOT。这时不能发 'C'，否则对端会以为要下一个文件。
    enum Phase { PhaseFile, PhaseData, PhaseEot };
    Phase phase = PhaseFile;
    int retries = kMaxRetry;
    quint8 expect = 0;
    bool haveSize = false;
    qint64 fileSize = 0;
    qint64 written = 0;
    QFile file;
    int code = RetryExceed;
#if 0
    // 日志里的阶段名。文件名阶段也会等全 0 结束包。
    auto phaseText = [](Phase which) -> const char * {
        if (which == PhaseFile)
            return "文件名/结束包";
        if (which == PhaseData)
            return "数据";
        return "第二个EOT";
    };
#endif

    while (retries > 0 && !m_cancel.load()) {
        if (phase == PhaseFile) {
            flushRx();
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 阶段=%1 剩余重试=%2 发 C")
                                      .arg(QString::fromUtf8(phaseText(phase)))
                                      .arg(retries);
            #endif
            sendByte(kC);
        }

        unsigned char mark = 0;
        QElapsedTimer timer;
        timer.start();
        int markCode = ByteTimeout;
        bool gotMark = false;
        while (timer.elapsed() < kResponseTimeoutMs) {
            const int left = kResponseTimeoutMs - static_cast<int>(timer.elapsed());
            markCode = waitByte(&mark, left);
            if (markCode != ByteReady)
                break;
            if (mark == kSoh || mark == kStx || mark == kEot || mark == kCan) {
                gotMark = true;
                break;
            }
        }

        if (markCode == ByteIdle) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 空闲超时 阶段=%1")
                                      .arg(QString::fromUtf8(phaseText(phase)));
            #endif
            code = IdleTimeout;
            break;
        }
        if (markCode == ByteCancel || m_cancel.load()) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 本机取消 阶段=%1")
                                      .arg(QString::fromUtf8(phaseText(phase)));
            #endif
            code = LocalAbort;
            break;
        }
        if (!gotMark) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 等包头超时 阶段=%1 剩余重试=%2")
                                      .arg(QString::fromUtf8(phaseText(phase)))
                                      .arg(retries - 1);
            #endif
            --retries;
            flushRx();
            if (phase == PhaseFile)
                continue;
            sendByte(kNak);
            continue;
        }
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 接收 包头 %1 阶段=%2")
                                  .arg(yMark(mark))
                                  .arg(QString::fromUtf8(phaseText(phase)));
        #endif

        if (mark == kCan) {
            unsigned char second = 0;
            const int secondCode = waitByte(&second, kResponseTimeoutMs);
            if (secondCode == ByteReady && second == kCan) {
                #if 0
                qDebug().noquote() << QStringLiteral("YMODEM 接收 连续 CAN，对端取消");
                #endif
                code = RemoteCancel;
                break;
            }
            if (secondCode == ByteIdle) {
                code = IdleTimeout;
                break;
            }
            if (secondCode == ByteCancel) {
                code = LocalAbort;
                break;
            }
            // 单个 CAN 不当成取消。后面那个字节如果是包头，留回缓存。
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 单个 CAN，下一字节=%1")
                                      .arg(secondCode == ByteReady ? yMark(second) : QStringLiteral("没有"));
            #endif
            if (secondCode == ByteReady) {
                QMutexLocker locker(&m_mutex);
                m_rx.prepend(char(second));
            }
            continue;
        }

        if (mark == kEot) {
            m_idleEnabled = true;
            retries = kMaxRetry;
            if (phase == PhaseData) {
                if (file.isOpen()) {
                    file.flush();
                    file.close();
                }
                // 第一个 EOT 回 NAK，等对端再发一次。
                #if 0
                qDebug().noquote() << QStringLiteral("YMODEM 接收 第一个 EOT，回 NAK 文件=%1 已写=%2")
                                          .arg(m_displayName)
                                          .arg(written);
                #endif
                phase = PhaseEot;
                sendByte(kNak);
                continue;
            }
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 后续 EOT，回 ACK，接着发 C");
            #endif
            sendByte(kAck);
            phase = PhaseFile;
            continue;
        }

        const int dataLen = (mark == kStx) ? kDataBytes : kHeaderBytes;
        const int checkLen = 2;
        QByteArray rest;
        const int restCode = readExact(&rest, 2 + dataLen + checkLen, kResponseTimeoutMs);
        if (restCode == ByteIdle) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 包体空闲超时 包头=%1 需要=%2")
                                      .arg(yMark(mark))
                                      .arg(2 + dataLen + checkLen);
            #endif
            code = IdleTimeout;
            break;
        }
        if (restCode == ByteCancel) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 包体中途取消 包头=%1").arg(yMark(mark));
            #endif
            code = LocalAbort;
            break;
        }
        if (restCode != ByteReady) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 包体没收齐 包头=%1 需要=%2 剩余重试=%3")
                                      .arg(yMark(mark))
                                      .arg(2 + dataLen + checkLen)
                                      .arg(retries - 1);
            #endif
            --retries;
            flushRx();
            sendByte(kNak);
            continue;
        }

        const quint8 seq = static_cast<quint8>(rest.at(0));
        const quint8 seqBar = static_cast<quint8>(rest.at(1));
        const QByteArray payload = rest.mid(2, dataLen);
        const QByteArray check = rest.mid(2 + dataLen, checkLen);
        const bool complementOk = static_cast<quint8>(seq ^ seqBar) == 0xFF;
        if (!complementOk || !checksumOk(payload, check, checkLen)) {
#if 0
            quint16 calcCrc = 0;
            for (int i = 0; i < payload.size(); ++i)
                calcCrc = crcUpdate(calcCrc, static_cast<quint8>(payload.at(i)));
            qDebug().noquote() << QStringLiteral("YMODEM 接收 包无效 seq=%1 反码=%2 反码%3 计算CRC=%4 包内=%5 剩余重试=%6")
                                      .arg(seq)
                                      .arg(seqBar, 2, 16, QLatin1Char('0'))
                                      .arg(complementOk ? QStringLiteral("正确") : QStringLiteral("错误"))
                                      .arg(calcCrc, 4, 16, QLatin1Char('0'))
                                      .arg(QString::fromLatin1(check.toHex(' ')))
                                      .arg(retries - 1);
#endif
            --retries;
            flushRx();
            sendByte(kNak);
            continue;
        }

        m_idleEnabled = true;
        retries = kMaxRetry;

        if (phase != PhaseData && seq == 0 && payloadIsZero(payload)) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 全 0 结束包，回 ACK 文件=%1 已写=%2")
                                      .arg(m_displayName)
                                      .arg(written);
            #endif
            sendByte(kAck);
            code = Ok;
            break;
        }

        if (phase != PhaseData && seq == 0) {
            const int nul = payload.indexOf('\0');
            const QByteArray nameBytes = nul >= 0 ? payload.left(nul) : payload;
            const QString base = QFileInfo(QString::fromLocal8Bit(nameBytes)).fileName();
            if (base.isEmpty() || base == QLatin1String(".") || base == QLatin1String("..")) {
                #if 0
                qDebug().noquote() << QStringLiteral("YMODEM 接收 文件名无效 原始=%1")
                                          .arg(QString::fromLatin1(nameBytes.toHex(' ')));
                #endif
                code = IoError;
                break;
            }
            haveSize = false;
            fileSize = 0;
            if (nul >= 0 && nul + 1 < payload.size()) {
                const QByteArray meta = payload.mid(nul + 1);
                int end = 0;
                while (end < meta.size() && meta.at(end) >= '0' && meta.at(end) <= '9')
                    ++end;
                if (end > 0) {
                    bool ok = false;
                    const qint64 parsed = meta.left(end).toLongLong(&ok, 10);
                    if (ok && parsed >= 0) {
                        fileSize = parsed;
                        haveSize = true;
                    }
                }
            }
            if (file.isOpen())
                file.close();
            file.setFileName(m_recvDir + QLatin1Char('/') + base);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                #if 0
                qDebug().noquote() << QStringLiteral("YMODEM 接收 建文件失败 路径=%1").arg(file.fileName());
                #endif
                code = IoError;
                break;
            }
            written = 0;
            expect = 1;
            m_displayName = base;
            phase = PhaseData;
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 文件名包 名=%1 长度=%2 路径=%3，回 ACK 再发 C")
                                      .arg(base)
                                      .arg(haveSize ? QString::number(fileSize) : QStringLiteral("未声明"))
                                      .arg(file.fileName());
            #endif
            sendByte(kAck);
            // ACK 之后再发 'C'，对端才开始数据包。
            sendByte(kC);
            emit fileProgress(m_displayName, 0, haveSize ? fileSize : -1);
            continue;
        }

        if (!file.isOpen()) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 没有打开的文件却收到 seq=%1，回 NAK 剩余重试=%2")
                                      .arg(seq)
                                      .arg(retries - 1);
            #endif
            --retries;
            sendByte(kNak);
            continue;
        }
        if (seq == expect) {
            qint64 count = payload.size();
            if (haveSize) {
                if (written >= fileSize)
                    count = 0;
                else if (written + count > fileSize)
                    count = fileSize - written;
            }
            if (count > 0 && file.write(payload.constData(), count) != count) {
                #if 0
                qDebug().noquote() << QStringLiteral("YMODEM 接收 写盘失败 seq=%1 想写=%2 路径=%3")
                                          .arg(seq)
                                          .arg(count)
                                          .arg(file.fileName());
                #endif
                code = IoError;
                break;
            }
            written += count;
            expect = static_cast<quint8>(expect + 1);
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 数据 seq=%1 本包写入=%2 累计=%3/%4")
                                      .arg(seq)
                                      .arg(count)
                                      .arg(written)
                                      .arg(haveSize ? QString::number(fileSize) : QStringLiteral("未声明"));
            #endif
            sendByte(kAck);
            emit fileProgress(m_displayName, written, haveSize ? fileSize : -1);
            continue;
        }
        if (seq == static_cast<quint8>(expect - 1)) {
            #if 0
            qDebug().noquote() << QStringLiteral("YMODEM 接收 重复块 seq=%1 期望=%2，只回 ACK")
                                      .arg(seq)
                                      .arg(expect);
            #endif
            sendByte(kAck);
            continue;
        }
        #if 0
        qDebug().noquote() << QStringLiteral("YMODEM 接收 序号跳变 收到=%1 期望=%2")
                                  .arg(seq)
                                  .arg(expect);
        #endif
        code = OutOfSync;
        break;
    }

    if (code != Ok && code != RemoteCancel && m_cancel.load())
        code = LocalAbort;
    if (file.isOpen()) {
        file.flush();
        file.close();
    }
    if (code != Ok && code != RemoteCancel)
        sendCancel();
    m_doneBytes = written;
    return code;
}
