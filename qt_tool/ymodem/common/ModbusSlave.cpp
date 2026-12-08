#include "ModbusSlave.h"
#include "ProtocolUtils.h"

#include <QTimer>

namespace {

constexpr int kMaxAdu = 260;

/** 整帧 CRC 是否符合 Modbus。帧太短直接算失败。 */
bool crcOk(const QByteArray &frame)
{
    if (frame.size() < 4)
        return false;
    const quint16 crc = ProtocolUtils::crc16Modbus(frame.left(frame.size() - 2));
    const quint8 lo = static_cast<quint8>(frame.at(frame.size() - 2));
    const quint8 hi = static_cast<quint8>(frame.at(frame.size() - 1));
    return crc == ((quint16(hi) << 8) | lo);
}

/** 已知请求的 RTU 整帧长度。不够字节返回 -1，功能码不认识返回 0。 */
int rtuLength(const QByteArray &buf)
{
    if (buf.size() < 2)
        return -1;
    switch (static_cast<quint8>(buf.at(1))) {
    case 0x01:
    case 0x02:
    case 0x03:
    case 0x04:
    case 0x05:
    case 0x06:
        return 8;
    case 0x10:
        if (buf.size() < 7)
            return -1;
        return 9 + static_cast<quint8>(buf.at(6));
    default:
        return 0;
    }
}

/** 异常 PDU：功能码最高位置 1，后面一个异常码。 */
QByteArray exceptionPdu(quint8 func, quint8 code)
{
    QByteArray pdu;
    pdu.append(static_cast<char>(func | 0x80));
    pdu.append(static_cast<char>(code));
    return pdu;
}

} // namespace

ModbusParser::ModbusParser(Mode mode)
    : m_mode(mode)
{
}

void ModbusParser::reset()
{
    m_buf.clear();
    m_echo.clear();
}

void ModbusParser::armEcho(const QByteArray &adu)
{
    if (m_mode == Mode::Rtu)
        m_echo = adu;
}

bool ModbusParser::waiting() const
{
    return !m_buf.isEmpty();
}

bool ModbusParser::holdEcho()
{
    if (m_echo.isEmpty() || m_buf.isEmpty())
        return false;
    if (m_buf.startsWith(m_echo)) {
        m_buf.remove(0, m_echo.size());
        m_echo.clear();
        return false;
    }
    if (m_echo.startsWith(m_buf))
        return true;
    m_echo.clear();
    return false;
}

QVector<ModbusRequest> ModbusParser::extract()
{
    QVector<ModbusRequest> found;
    if (m_mode == Mode::Tcp) {
        while (m_buf.size() >= 7) {
            const int protocol = (static_cast<quint8>(m_buf.at(2)) << 8) | static_cast<quint8>(m_buf.at(3));
            const int length = (static_cast<quint8>(m_buf.at(4)) << 8) | static_cast<quint8>(m_buf.at(5));
            if (protocol != 0 || length < 2 || length > 254) {
                m_buf.remove(0, 1);
                continue;
            }
            const int total = 6 + length;
            if (m_buf.size() < total)
                break;
            ModbusRequest request;
            request.transactionId = (static_cast<quint8>(m_buf.at(0)) << 8) | static_cast<quint8>(m_buf.at(1));
            request.unitId = static_cast<quint8>(m_buf.at(6));
            request.pdu = m_buf.mid(7, length - 1);
            m_buf.remove(0, total);
            found.append(request);
        }
        return found;
    }

    while (m_buf.size() >= 2) {
        const int need = rtuLength(m_buf);
        if (need < 0 || need == 0)
            break;
        if (need > kMaxAdu) {
            m_buf.remove(0, 1);
            continue;
        }
        if (m_buf.size() < need)
            break;
        const QByteArray frame = m_buf.left(need);
        if (!crcOk(frame)) {
            m_buf.remove(0, 1);
            continue;
        }
        ModbusRequest request;
        request.unitId = static_cast<quint8>(frame.at(0));
        request.pdu = frame.mid(1, need - 3);
        m_buf.remove(0, need);
        found.append(request);
    }
    return found;
}

QVector<ModbusRequest> ModbusParser::push(const QByteArray &chunk)
{
    if (!chunk.isEmpty())
        m_buf.append(chunk);
    if (m_buf.size() > kMaxAdu * 4)
        m_buf.remove(0, m_buf.size() - kMaxAdu * 2);
    if (holdEcho())
        return {};
    return extract();
}

QVector<ModbusRequest> ModbusParser::flushIdle()
{
    if (holdEcho()) {
        m_buf.clear();
        m_echo.clear();
        return {};
    }
    QVector<ModbusRequest> found = extract();
    if (m_mode == Mode::Rtu && m_buf.size() >= 4 && crcOk(m_buf)) {
        ModbusRequest request;
        request.unitId = static_cast<quint8>(m_buf.at(0));
        request.pdu = m_buf.mid(1, m_buf.size() - 3);
        if (!request.pdu.isEmpty())
            found.append(request);
    }
    m_buf.clear();
    return found;
}

QByteArray ModbusParser::encode(const ModbusRequest &request, const QByteArray &pdu) const
{
    if (pdu.isEmpty())
        return {};
    if (m_mode == Mode::Tcp) {
        const int length = pdu.size() + 1;
        QByteArray adu;
        adu.append(static_cast<char>((request.transactionId >> 8) & 0xFF));
        adu.append(static_cast<char>(request.transactionId & 0xFF));
        adu.append('\0');
        adu.append('\0');
        adu.append(static_cast<char>((length >> 8) & 0xFF));
        adu.append(static_cast<char>(length & 0xFF));
        adu.append(static_cast<char>(request.unitId));
        adu.append(pdu);
        return adu;
    }
    QByteArray adu;
    adu.append(static_cast<char>(request.unitId));
    adu.append(pdu);
    return ProtocolUtils::appendCrc16Modbus(adu);
}

void ModbusMap::setUnitId(int unitId)
{
    m_unitId = qBound(0, unitId, 255);
}

void ModbusMap::setRegisters(const QMap<int, quint16> &registers)
{
    m_registers = registers;
}

QByteArray ModbusMap::replyPdu(quint8 unitId, const QByteArray &pdu, QMap<int, quint16> *written)
{
    if (m_unitId < 0 || m_unitId > 255 || unitId != static_cast<quint8>(m_unitId))
        return {};
    if (pdu.isEmpty())
        return {};
    const quint8 func = static_cast<quint8>(pdu.at(0));
    if (func & 0x80)
        return {};
    if (func == 0x06 || func == 0x10)
        return writeReply(func, pdu, written);
    if (func != 0x03 && func != 0x04)
        return exceptionPdu(func, 0x01);
    if (pdu.size() != 5)
        return exceptionPdu(func, 0x03);

    const int start = (static_cast<quint8>(pdu.at(1)) << 8) | static_cast<quint8>(pdu.at(2));
    const int qty = (static_cast<quint8>(pdu.at(3)) << 8) | static_cast<quint8>(pdu.at(4));
    if (qty < 1 || qty > 125)
        return exceptionPdu(func, 0x03);
    if (start > 65535 - (qty - 1))
        return exceptionPdu(func, 0x02);

    for (int i = 0; i < qty; ++i) {
        if (!m_registers.contains(start + i))
            return exceptionPdu(func, 0x02);
    }

    QByteArray reply;
    reply.append(static_cast<char>(func));
    reply.append(static_cast<char>(qty * 2));
    for (int i = 0; i < qty; ++i) {
        const quint16 value = m_registers.value(start + i);
        reply.append(static_cast<char>((value >> 8) & 0xFF));
        reply.append(static_cast<char>(value & 0xFF));
    }
    return reply;
}

QByteArray ModbusMap::writeReply(quint8 func, const QByteArray &pdu, QMap<int, quint16> *written)
{
    if (func == 0x06) {
        if (pdu.size() != 5)
            return exceptionPdu(func, 0x03);
        const int address = (static_cast<quint8>(pdu.at(1)) << 8) | static_cast<quint8>(pdu.at(2));
        if (!m_registers.contains(address))
            return exceptionPdu(func, 0x02);
        const quint16 value = (static_cast<quint8>(pdu.at(3)) << 8) | static_cast<quint8>(pdu.at(4));
        m_registers.insert(address, value);
        if (written)
            written->insert(address, value);
        return pdu;
    }

    if (pdu.size() < 6)
        return exceptionPdu(func, 0x03);
    const int start = (static_cast<quint8>(pdu.at(1)) << 8) | static_cast<quint8>(pdu.at(2));
    const int qty = (static_cast<quint8>(pdu.at(3)) << 8) | static_cast<quint8>(pdu.at(4));
    const int bytes = static_cast<quint8>(pdu.at(5));
    if (qty < 1 || qty > 123 || bytes != qty * 2 || pdu.size() != 6 + bytes)
        return exceptionPdu(func, 0x03);
    if (start > 65535 - (qty - 1))
        return exceptionPdu(func, 0x02);
    for (int i = 0; i < qty; ++i) {
        if (!m_registers.contains(start + i))
            return exceptionPdu(func, 0x02);
    }
    QMap<int, quint16> updates;
    for (int i = 0; i < qty; ++i) {
        const int pos = 6 + i * 2;
        const quint16 value = (static_cast<quint8>(pdu.at(pos)) << 8) | static_cast<quint8>(pdu.at(pos + 1));
        updates.insert(start + i, value);
    }
    for (auto it = updates.constBegin(); it != updates.constEnd(); ++it)
        m_registers.insert(it.key(), it.value());
    if (written)
        *written = updates;
    return pdu.left(5);
}

ModbusSession::ModbusSession(ModbusParser::Mode mode, QObject *parent)
    : QObject(parent)
    , m_parser(mode)
    , m_mode(mode)
{
    m_idleTimer = new QTimer(this);
    m_idleTimer->setSingleShot(true);
    connect(m_idleTimer, &QTimer::timeout, this, &ModbusSession::onIdle);
    m_replyTimer = new QTimer(this);
    m_replyTimer->setSingleShot(true);
    connect(m_replyTimer, &QTimer::timeout, this, &ModbusSession::onReply);
    m_masterTimer = new QTimer(this);
    m_masterTimer->setSingleShot(true);
    connect(m_masterTimer, &QTimer::timeout, this, &ModbusSession::onMasterTimeout);
}

void ModbusSession::bind(IoSource *source)
{
    if (m_source)
        disconnect(m_source, nullptr, this, nullptr);
    m_source = source;
    if (!m_source)
        return;
    connect(m_source, &IoSource::ioDataReceived, this, &ModbusSession::onData, Qt::QueuedConnection);
}

void ModbusSession::stopSlaveQueue()
{
    m_idleTimer->stop();
    m_replyTimer->stop();
    m_queue.clear();
}

void ModbusSession::setLinkOpen(bool open)
{
    m_linkOpen = open;
    if (m_linkOpen)
        return;
    stopSlaveQueue();
    m_parser.reset();
    m_masterQueue.clear();
    m_masterWait = false;
    m_masterTimer->stop();
    m_masterBuf.clear();
}

void ModbusSession::setEnabled(bool enabled)
{
    m_enabled = enabled;
    if (!m_enabled)
        stopSlaveQueue();
}

void ModbusSession::setUnitId(int unitId)
{
    m_map.setUnitId(unitId);
}

void ModbusSession::setReplyDelayMs(int ms)
{
    m_delayMs = qMax(0, ms);
}

void ModbusSession::setIdleMs(int ms)
{
    m_idleMs = qBound(4, ms, 50);
}

void ModbusSession::setRegisters(const QMap<int, quint16> &registers)
{
    m_map.setRegisters(registers);
}

void ModbusSession::onData(const IoPacket &packet)
{
    if (!m_linkOpen || packet.data.isEmpty())
        return;
    if (m_masterWait)
        takeMasterBytes(packet.data);
    if (!m_enabled)
        return;
    accept(m_parser.push(packet.data));
    if (m_mode != ModbusParser::Mode::Rtu)
        return;
    if (m_parser.waiting())
        m_idleTimer->start(m_idleMs);
    else
        m_idleTimer->stop();
}

void ModbusSession::onIdle()
{
    accept(m_parser.flushIdle());
}

void ModbusSession::accept(const QVector<ModbusRequest> &requests)
{
    for (const ModbusRequest &request : requests) {
        QMap<int, quint16> written;
        const QByteArray pdu = m_map.replyPdu(request.unitId, request.pdu, &written);
        if (pdu.isEmpty())
            continue;
        const QByteArray adu = m_parser.encode(request, pdu);
        if (adu.isEmpty())
            continue;
        m_queue.append(adu);
        if (!written.isEmpty())
            emit slaveWritten(written);
    }
    if (!m_queue.isEmpty() && !m_replyTimer->isActive())
        m_replyTimer->start(m_delayMs);
}

void ModbusSession::onReply()
{
    if (!m_enabled || !m_linkOpen || m_queue.isEmpty()) {
        m_queue.clear();
        return;
    }
    const QByteArray adu = m_queue.takeFirst();
    m_parser.armEcho(adu);
    emit replyReady(adu);
    if (!m_queue.isEmpty())
        m_replyTimer->start(m_delayMs);
}

namespace {

/** 03 或 04 的读请求 PDU。 */
QByteArray readPdu(quint8 func, int start, int quantity)
{
    QByteArray pdu;
    pdu.append(static_cast<char>(func));
    pdu.append(static_cast<char>((start >> 8) & 0xFF));
    pdu.append(static_cast<char>(start & 0xFF));
    pdu.append(static_cast<char>((quantity >> 8) & 0xFF));
    pdu.append(static_cast<char>(quantity & 0xFF));
    return pdu;
}

/** 一个寄存器走 06，多个走 16。 */
QByteArray writePdu(int start, const QVector<quint16> &values)
{
    QByteArray pdu;
    if (values.size() == 1) {
        pdu.append(static_cast<char>(0x06));
        pdu.append(static_cast<char>((start >> 8) & 0xFF));
        pdu.append(static_cast<char>(start & 0xFF));
        pdu.append(static_cast<char>((values.at(0) >> 8) & 0xFF));
        pdu.append(static_cast<char>(values.at(0) & 0xFF));
        return pdu;
    }
    pdu.append(static_cast<char>(0x10));
    pdu.append(static_cast<char>((start >> 8) & 0xFF));
    pdu.append(static_cast<char>(start & 0xFF));
    pdu.append(static_cast<char>((values.size() >> 8) & 0xFF));
    pdu.append(static_cast<char>(values.size() & 0xFF));
    pdu.append(static_cast<char>(values.size() * 2));
    for (quint16 value : values) {
        pdu.append(static_cast<char>((value >> 8) & 0xFF));
        pdu.append(static_cast<char>(value & 0xFF));
    }
    return pdu;
}

/** 异常码换成界面用的英文源文。 */
QString exceptionReason(quint8 code)
{
    if (code == 0x02)
        return QStringLiteral("Address is not on the device");
    if (code == 0x03)
        return QStringLiteral("Illegal value");
    if (code == 0x01)
        return QStringLiteral("Function not supported");
    return QStringLiteral("Device exception");
}

} // namespace

bool ModbusSession::masterBusy() const
{
    return m_masterWait || !m_masterQueue.isEmpty();
}

void ModbusSession::readRegisters(int unitId, bool input, int start, int quantity, bool showLog)
{
    MasterJob job;
    job.unitId = static_cast<quint8>(unitId);
    job.func = input ? 0x04 : 0x03;
    job.start = start;
    job.quantity = quantity;
    job.pdu = readPdu(job.func, start, quantity);
    job.isRead = true;
    job.showLog = showLog;
    enqueueMaster(job);
}

void ModbusSession::writeRegisters(int unitId, int start, const QVector<quint16> &values, bool showLog)
{
    if (values.isEmpty())
        return;
    int offset = 0;
    while (offset < values.size()) {
        const int count = qMin(123, values.size() - offset);
        MasterJob job;
        job.unitId = static_cast<quint8>(unitId);
        job.start = start + offset;
        job.quantity = count;
        job.payload = values.mid(offset, count);
        job.pdu = writePdu(job.start, job.payload);
        job.func = static_cast<quint8>(job.pdu.at(0));
        job.isRead = false;
        job.showLog = showLog;
        enqueueMaster(job);
        offset += count;
    }
}

void ModbusSession::enqueueMaster(const MasterJob &job)
{
    if (!m_linkOpen || job.pdu.isEmpty())
        return;
    m_masterQueue.append(job);
    pumpMaster();
}

void ModbusSession::pumpMaster()
{
    if (m_masterWait || m_masterQueue.isEmpty() || !m_linkOpen)
        return;
    m_masterJob = m_masterQueue.takeFirst();
    if (m_mode == ModbusParser::Mode::Tcp)
        m_transactionId = m_transactionId == 65535 ? 1 : static_cast<quint16>(m_transactionId + 1);
    ModbusRequest request;
    request.unitId = m_masterJob.unitId;
    request.transactionId = m_transactionId;
    request.pdu = m_masterJob.pdu;
    m_masterJob.adu = m_parser.encode(request, m_masterJob.pdu);
    m_masterBuf.clear();
    m_masterWait = true;
    // 适配器把发出的请求又收进来时，从站解析不要把它当成别人的读取。
    m_parser.armEcho(m_masterJob.adu);
    emit masterReady(m_masterJob.adu, m_masterJob.showLog);
    m_masterTimer->start(1000);
}

void ModbusSession::dropMasterEcho()
{
    const QByteArray &adu = m_masterJob.adu;
    if (adu.isEmpty() || m_masterBuf.isEmpty())
        return;
    if (m_masterBuf.startsWith(adu))
        m_masterBuf.remove(0, adu.size());
}

bool ModbusSession::pullMasterFrame(QByteArray *pdu)
{
    if (m_mode == ModbusParser::Mode::Tcp) {
        while (m_masterBuf.size() >= 7) {
            const int protocol = (static_cast<quint8>(m_masterBuf.at(2)) << 8) | static_cast<quint8>(m_masterBuf.at(3));
            const int length = (static_cast<quint8>(m_masterBuf.at(4)) << 8) | static_cast<quint8>(m_masterBuf.at(5));
            if (protocol != 0 || length < 2 || length > 254) {
                m_masterBuf.remove(0, 1);
                continue;
            }
            const int total = 6 + length;
            if (m_masterBuf.size() < total)
                return false;
            const int tid = (static_cast<quint8>(m_masterBuf.at(0)) << 8) | static_cast<quint8>(m_masterBuf.at(1));
            const quint8 unit = static_cast<quint8>(m_masterBuf.at(6));
            const QByteArray framePdu = m_masterBuf.mid(7, length - 1);
            m_masterBuf.remove(0, total);
            if (tid != m_transactionId || unit != m_masterJob.unitId || framePdu.isEmpty())
                continue;
            *pdu = framePdu;
            return true;
        }
        return false;
    }

    dropMasterEcho();
    if (!m_masterJob.adu.isEmpty() && m_masterBuf.size() < m_masterJob.adu.size() && m_masterJob.adu.startsWith(m_masterBuf))
        return false;
    while (m_masterBuf.size() >= 5) {
        const quint8 unit = static_cast<quint8>(m_masterBuf.at(0));
        const quint8 func = static_cast<quint8>(m_masterBuf.at(1));
        if (unit != m_masterJob.unitId) {
            m_masterBuf.remove(0, 1);
            continue;
        }
        int need = 0;
        if (func & 0x80)
            need = 5;
        else if (func == 0x03 || func == 0x04)
            need = 5 + static_cast<quint8>(m_masterBuf.at(2));
        else if (func == 0x06 || func == 0x10)
            need = 8;
        else {
            m_masterBuf.remove(0, 1);
            continue;
        }
        if (need < 5 || need > 260) {
            m_masterBuf.remove(0, 1);
            continue;
        }
        if (m_masterBuf.size() < need)
            return false;
        const QByteArray frame = m_masterBuf.left(need);
        if (!crcOk(frame)) {
            m_masterBuf.remove(0, 1);
            continue;
        }
        m_masterBuf.remove(0, need);
        *pdu = frame.mid(1, need - 3);
        return true;
    }
    return false;
}

void ModbusSession::takeMasterBytes(const QByteArray &chunk)
{
    m_masterBuf.append(chunk);
    if (m_masterBuf.size() > 1024)
        m_masterBuf.remove(0, m_masterBuf.size() - 512);
    QByteArray pdu;
    if (!pullMasterFrame(&pdu) || pdu.isEmpty())
        return;
    const quint8 func = static_cast<quint8>(pdu.at(0));
    if (func & 0x80) {
        const quint8 code = pdu.size() > 1 ? static_cast<quint8>(pdu.at(1)) : 0;
        finishMaster(false, exceptionReason(code), {});
        return;
    }
    if ((func & 0x7F) != m_masterJob.func) {
        finishMaster(false, QStringLiteral("Bad response"), {});
        return;
    }
    if (!m_masterJob.isRead) {
        finishMaster(true, QStringLiteral("Written"), m_masterJob.payload);
        return;
    }
    const int bytes = m_masterJob.quantity * 2;
    if (pdu.size() != 2 + bytes || static_cast<quint8>(pdu.at(1)) != bytes) {
        finishMaster(false, QStringLiteral("Bad response"), {});
        return;
    }
    QVector<quint16> values;
    values.reserve(m_masterJob.quantity);
    for (int i = 0; i < m_masterJob.quantity; ++i) {
        const int pos = 2 + i * 2;
        const quint16 value = (static_cast<quint8>(pdu.at(pos)) << 8) | static_cast<quint8>(pdu.at(pos + 1));
        values.append(value);
    }
    finishMaster(true, QString(), values);
}

void ModbusSession::finishMaster(bool ok, const QString &reason, const QVector<quint16> &values)
{
    const bool isRead = m_masterJob.isRead;
    const int start = m_masterJob.start;
    m_masterWait = false;
    m_masterTimer->stop();
    m_masterBuf.clear();
    emit masterDone(isRead, ok, reason, start, values);
    pumpMaster();
}

void ModbusSession::onMasterTimeout()
{
    if (!m_masterWait)
        return;
    finishMaster(false, QStringLiteral("No response"), {});
}
