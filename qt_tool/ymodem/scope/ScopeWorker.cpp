#include "ScopeWorker.h"
#include "common/ProtocolUtils.h"

#include <QDebug>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr char kMagic0 = 0x55;
constexpr char kMagic1 = static_cast<char>(0xAA);

quint16 readU16(const char *p)
{
    return quint16(quint8(p[0]) | (quint16(quint8(p[1])) << 8));
}

quint32 readU32(const char *p)
{
    return quint32(quint8(p[0]))
        | (quint32(quint8(p[1])) << 8)
        | (quint32(quint8(p[2])) << 16)
        | (quint32(quint8(p[3])) << 24);
}

float readF32(const char *p)
{
    const quint32 u = readU32(p);
    float value = 0;
    std::memcpy(&value, &u, sizeof(value));
    return value;
}

int wireBytes(int bits)
{
    return bits <= 16 ? 2 : 4;
}

} // namespace

ScopeWorker::ScopeWorker(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<ScopeFrame>("ScopeFrame");
}

void ScopeWorker::start()
{
    if (m_timer)
        return;
    m_timer = new QTimer(this);
    m_timer->setInterval(40);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        if (!m_dirty)
            return;
        if (m_follow && m_sampleIndex > 0) {
            const double latest = latestTime();
            m_viewUpper = latest;
            m_viewLower = latest - m_span;
        }
        render();
        m_dirty = false;
    });
    m_timer->start();
}

void ScopeWorker::shutdown()
{
    if (m_timer)
        m_timer->stop();
}

void ScopeWorker::feed(const QByteArray &data)
{
    if (data.isEmpty())
        return;
    m_buf.append(data);
    if (m_buf.size() > 1024 * 1024)
        m_buf.remove(0, m_buf.size() - 64 * 1024);
    parse();
}

void ScopeWorker::setView(double lower, double upper, bool follow)
{
    if (upper < lower)
        std::swap(lower, upper);
    if (upper - lower < kMinSpan)
        upper = lower + kMinSpan;
    if (upper - lower > kHistorySec) {
        const double mid = (lower + upper) / 2.0;
        lower = mid - kHistorySec / 2.0;
        upper = mid + kHistorySec / 2.0;
    }
    m_viewLower = lower;
    m_viewUpper = upper;
    m_span = upper - lower;
    m_follow = follow;
    render();
}

void ScopeWorker::clear()
{
    resetWave();
    m_viewLower = -m_span;
    m_viewUpper = 0;
    render();
}

void ScopeWorker::parse()
{
    while (m_buf.size() >= 4) {
        const int magic = m_buf.indexOf(QByteArray(1, kMagic0) + kMagic1);
        // indexOf of two bytes:
        int at = -1;
        for (int i = 0; i + 1 < m_buf.size(); ++i) {
            if (m_buf.at(i) == kMagic0 && m_buf.at(i + 1) == kMagic1) {
                at = i;
                break;
            }
        }
        Q_UNUSED(magic);
        if (at < 0) {
            m_buf = m_buf.right(1);
            return;
        }
        if (at > 0)
            m_buf.remove(0, at);
        const int used = takeFrame();
        if (used == 0)
            return;
        if (used < 0) {
            m_buf.remove(0, 1);
            continue;
        }
        m_buf.remove(0, used);
    }
}

int ScopeWorker::takeFrame()
{
    if (m_buf.size() < 4)
        return 0;
    const quint8 type = quint8(m_buf.at(2));
    const int channels = quint8(m_buf.at(3));
    if (channels < 1 || channels > kMaxChannels)
        return -1;
    if (type == 0x01) {
        const int total = 12 + 4 * channels;
        if (m_buf.size() < total)
            return 0;
        const QByteArray crcArea = m_buf.mid(2, total - 4);
        const quint16 expect = readU16(m_buf.constData() + total - 2);
        if (ProtocolUtils::crc16Modbus(crcArea) != expect)
            return -1;
        if (!takeSetup(m_buf.left(total)))
            return -1;
        return total;
    }
    if (type != 0x02 || !m_configured)
        return -1;
    if (m_buf.size() < 10)
        return 0;
    const int samples = readU16(m_buf.constData() + 6);
    if (samples < 1 || samples > kMaxSamples)
        return -1;
    const int payload = samples * channels * wireBytes(m_bits);
    const int total = 10 + payload;
    if (m_buf.size() < total)
        return 0;
    const QByteArray crcArea = m_buf.mid(2, total - 4);
    const quint16 expect = readU16(m_buf.constData() + total - 2);
    if (ProtocolUtils::crc16Modbus(crcArea) != expect)
        return -1;
    takeData(m_buf.left(total));
    return total;
}

bool ScopeWorker::takeSetup(const QByteArray &body)
{
    const int channels = quint8(body.at(3));
    const int bits = quint8(body.at(4));
    const int coding = quint8(body.at(5));
    if (bits < 8 || bits > 32 || (coding != 0 && coding != 1))
        return false;
    m_bits = bits;
    m_bipolar = coding == 0;
    const quint32 dtNs = readU32(body.constData() + 6);
    m_dtSec = dtNs > 0 ? double(dtNs) * 1e-9 : 0;
    m_channels.resize(channels);
    float full = 0;
    for (int i = 0; i < channels; ++i) {
        const float amp = std::fabs(readF32(body.constData() + 10 + i * 4));
        m_channels[i] = Channel();
        m_channels[i].amplitude = amp > 0 ? amp : 1;
        full = std::max(full, m_channels[i].amplitude);
    }
    m_configured = m_dtSec > 0;
    resetWave();
    ensureBuckets();
#if 0
    /* 核对设置帧时再打开。每帧都打印会拖住接收线程。 */
    qDebug().noquote() << QStringLiteral("示波器设置 通道=%1 位数=%2 编码=%3 间隔=%4ns 幅度=%5V")
                              .arg(channels)
                              .arg(bits)
                              .arg(m_bipolar ? QStringLiteral("有符号") : QStringLiteral("无符号"))
                              .arg(dtNs)
                              .arg(double(full), 0, 'f', 3);
#endif
    emit setupReady(channels, m_bipolar, full > 0 ? full : 1);
    return m_configured;
}

bool ScopeWorker::takeData(const QByteArray &body)
{
    const int channels = quint8(body.at(3));
    if (!m_configured || channels != m_channels.size() || m_dtSec <= 0)
        return false;
    const quint16 seq = readU16(body.constData() + 4);
    const int samples = readU16(body.constData() + 6);
    if (m_hasSeq) {
        const int jump = (seq - quint16(m_seq + 1)) & 0xffff;
        if (jump > 0 && jump < 1000)
            m_sampleIndex += qint64(jump) * samples;
    }
    m_seq = seq;
    m_hasSeq = true;
    const int width = wireBytes(m_bits);
    const char *p = body.constData() + 8;
    const double denomBi = std::ldexp(1.0, m_bits - 1);
    const double denomUni = std::ldexp(1.0, m_bits) - 1.0;
#if 0
    /* 核对原始计数时把 0 改成 1。统计只为打印，关掉后热路径不再分配字符串。 */
    QVector<double> firstRaw(channels, 0);
    QVector<double> minRaw(channels, 0);
    QVector<double> maxRaw(channels, 0);
#endif
    for (int s = 0; s < samples; ++s) {
        for (int ch = 0; ch < channels; ++ch) {
            double raw = 0;
            if (width == 2) {
                raw = m_bipolar ? double(qint16(readU16(p))) : double(readU16(p));
            } else {
                const quint32 u = readU32(p);
                raw = m_bipolar ? double(qint32(u)) : double(u);
            }
            p += width;
#if 0
            if (s == 0) {
                firstRaw[ch] = raw;
                minRaw[ch] = raw;
                maxRaw[ch] = raw;
            } else {
                minRaw[ch] = std::min(minRaw[ch], raw);
                maxRaw[ch] = std::max(maxRaw[ch], raw);
            }
#endif
            const double scale = m_bipolar ? denomBi : denomUni;
            const float voltage = float(raw / scale * m_channels[ch].amplitude);
            pushVoltage(ch, voltage);
        }
        ++m_sampleIndex;
    }
#if 0
    /* 示波器仍画电压。这里把原始计数打到应用程序输出，用来核对换算。 */
    QString line = QStringLiteral("示波器原始 seq=%1 点数=%2").arg(seq).arg(samples);
    for (int ch = 0; ch < channels; ++ch) {
        line += QStringLiteral(" 通道%1=%2[%3,%4]")
                    .arg(ch)
                    .arg(firstRaw[ch], 0, 'f', 0)
                    .arg(minRaw[ch], 0, 'f', 0)
                    .arg(maxRaw[ch], 0, 'f', 0);
    }
    qDebug().noquote() << line;
#endif
    m_dirty = true;
    return true;
}

void ScopeWorker::pushVoltage(int channel, float voltage)
{
    if (channel < 0 || channel >= m_channels.size())
        return;
    Channel &slot = m_channels[channel];
    if (slot.mins.isEmpty())
        return;
    if (slot.fill == 0) {
        slot.accMin = voltage;
        slot.accMax = voltage;
    } else {
        slot.accMin = std::min(slot.accMin, voltage);
        slot.accMax = std::max(slot.accMax, voltage);
    }
    if (++slot.fill < kBucket)
        return;
    if (slot.count < slot.mins.size()) {
        slot.mins[slot.count] = slot.accMin;
        slot.maxs[slot.count] = slot.accMax;
        ++slot.count;
    } else {
        slot.mins[slot.head] = slot.accMin;
        slot.maxs[slot.head] = slot.accMax;
        slot.head = (slot.head + 1) % slot.mins.size();
        ++slot.origin;
    }
    slot.fill = 0;
}

void ScopeWorker::render()
{
    if (m_channels.isEmpty())
        return;
    ScopeFrame frame;
    frame.latest = latestTime();
    frame.oldest = oldestTime();
    frame.follow = m_follow;
    frame.viewLower = m_viewLower;
    frame.viewUpper = m_viewUpper;
    frame.hasOverview = true;
    frame.curves.resize(m_channels.size());
    frame.overview.resize(m_channels.size());
    const double overviewEnd = qMax(frame.latest, frame.oldest + secondsPerBucket());
    for (int ch = 0; ch < m_channels.size(); ++ch) {
        frame.curves[ch] = buildTrace(m_channels[ch], m_viewLower, m_viewUpper, 1600);
        frame.overview[ch] = buildTrace(m_channels[ch], frame.oldest, overviewEnd, 800);
    }
    emit frameReady(frame);
}

ScopeTrace ScopeWorker::buildTrace(const Channel &channel, double t0, double t1, int columns) const
{
    ScopeTrace trace;
    const double dt = secondsPerBucket();
    if (dt <= 0 || t1 <= t0 || channel.mins.isEmpty())
        return trace;
    const qint64 first = channel.origin;
    qint64 last = channel.origin + channel.count;
    if (channel.fill > 0)
        ++last;
    const qint64 b0 = qMax(first, qint64(std::floor(t0 / dt)));
    const qint64 b1 = qMin(last, qint64(std::ceil(t1 / dt)));
    if (b1 <= b0)
        return trace;
    const qint64 span = b1 - b0;
    const qint64 group = qMax(qint64(1), span / qMax(1, columns));
    trace.x.reserve(int(span / group) + 2);
    trace.y.reserve(trace.x.capacity());
    for (qint64 b = b0; b < b1; ) {
        const qint64 end = qMin(b1, b + group);
        float mn = 0;
        float mx = 0;
        bool any = false;
        for (qint64 i = b; i < end; ++i) {
            float lo = 0;
            float hi = 0;
            if (!bucketValue(channel, i, &lo, &hi))
                continue;
            if (!any || lo < mn)
                mn = lo;
            if (!any || hi > mx)
                mx = hi;
            any = true;
        }
        if (any) {
            trace.x.append((b + (end - b) * 0.5) * dt);
            trace.y.append(0.5 * (double(mn) + double(mx)));
        }
        b = end;
    }
    return trace;
}

bool ScopeWorker::bucketValue(const Channel &channel, qint64 absolute, float *minValue, float *maxValue) const
{
    const qint64 end = channel.origin + channel.count;
    if (absolute == end && channel.fill > 0) {
        *minValue = channel.accMin;
        *maxValue = channel.accMax;
        return true;
    }
    if (channel.mins.isEmpty() || absolute < channel.origin || absolute >= end)
        return false;
    const int phys = (channel.head + int(absolute - channel.origin)) % channel.mins.size();
    *minValue = channel.mins[phys];
    *maxValue = channel.maxs[phys];
    return true;
}

void ScopeWorker::resetWave()
{
    m_sampleIndex = 0;
    m_hasSeq = false;
    m_seq = 0;
    for (int i = 0; i < m_channels.size(); ++i) {
        Channel &channel = m_channels[i];
        channel.head = 0;
        channel.count = 0;
        channel.origin = 0;
        channel.fill = 0;
    }
}

void ScopeWorker::ensureBuckets()
{
    const int capacity = bucketCapacity();
    for (int i = 0; i < m_channels.size(); ++i) {
        Channel &channel = m_channels[i];
        if (channel.mins.size() == capacity)
            continue;
        channel.mins.resize(capacity);
        channel.maxs.resize(capacity);
        channel.head = 0;
        channel.count = 0;
        channel.origin = 0;
        channel.fill = 0;
    }
}

int ScopeWorker::bucketCapacity() const
{
    const double dt = secondsPerBucket();
    if (dt <= 0)
        return 8;
    const int fit = int(kHistorySec / dt) + 4;
    return qBound(8, fit, 2000000);
}

double ScopeWorker::secondsPerBucket() const
{
    return m_dtSec > 0 ? double(kBucket) * m_dtSec : 0;
}

double ScopeWorker::latestTime() const
{
    if (m_sampleIndex <= 0 || m_dtSec <= 0)
        return 0;
    return double(m_sampleIndex - 1) * m_dtSec;
}

double ScopeWorker::oldestTime() const
{
    if (m_channels.isEmpty())
        return 0;
    return m_channels[0].origin * secondsPerBucket();
}
