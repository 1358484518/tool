#include "AssistChannel.h"
#include "FastTextView.h"
#include "ProtocolUtils.h"

#include <QFile>
#include <QTimer>

AssistChannel::AssistChannel(FastTextView *view, QObject *parent)
    : QObject(parent)
    , m_view(view)
{
    m_flushTimer = new QTimer(this);
    m_flushTimer->setSingleShot(true);
    connect(m_flushTimer, &QTimer::timeout, this, [this]() { flushFile(); });
}

AssistChannel::~AssistChannel()
{
    flushFile();
}

void AssistChannel::setHexSend(bool on) { m_hexSend = on; }
void AssistChannel::setLineEnding(int ending) { m_lineEnding = ending; }
void AssistChannel::setAddCrc(bool on) { m_addCrc = on; }
void AssistChannel::setShowSend(bool on) { m_showSend = on; }
void AssistChannel::setShowTimestamp(bool on) { m_showTimestamp = on; }
void AssistChannel::setPaused(bool on) { m_paused = on; }
void AssistChannel::setFollowBottom(bool on) { m_followBottom = on; }
void AssistChannel::setShowDirection(bool on) { m_showDirection = on; }
void AssistChannel::setShowAddress(bool on) { m_showAddress = on; }

void AssistChannel::setAutoSave(bool enabled, const QString &path)
{
    if (!enabled) {
        flushFile();
        closeFile();
        m_autoSave = false;
        return;
    }
    m_path = path;
    m_autoSave = openFile();
}

void AssistChannel::submitText(const QString &text, const QString &peer, quint16 port)
{
    const QByteArray data = ProtocolUtils::encodeSendPayload(text, m_hexSend, m_lineEnding, m_addCrc, m_local8Bit);
    deliver(data, peer, port);
}

void AssistChannel::submitBytes(const QByteArray &data, const QString &peer, quint16 port)
{
    deliver(data, peer, port);
}

void AssistChannel::receive(const QByteArray &data, const QString &peer, quint16 port)
{
    if (data.isEmpty())
        return;
    // 先保存再决定画不画。暂停时文件里仍有这一包。
    saveReceive(data);
    if (m_view)
        m_view->appendTraffic(false, true, m_paused, prefixFor(false, peer, port), data,
                              m_followBottom, breakBeforeRecord());
}

void AssistChannel::showSent(const QByteArray &data)
{
    if (data.isEmpty() || !m_view)
        return;
    // 调用方已经把字节写进链路。这里只按显示发送画出来，避免再走一遍 bytesReady。
    m_view->appendTraffic(true, m_showSend, m_paused, prefixFor(true, QString(), 0), data,
                          m_followBottom, breakBeforeRecord());
}

QString AssistChannel::prefixFor(bool isSend, const QString &peer, quint16 port) const
{
    QString prefix;
    if (isSend)
        prefix = QStringLiteral("[TX] ");
    else if (m_showDirection)
        prefix = QStringLiteral("[RX] ");
    if (m_showAddress && !peer.isEmpty())
        prefix += QStringLiteral("[%1:%2] ").arg(peer).arg(port);
    return prefix;
}

void AssistChannel::deliver(const QByteArray &data, const QString &peer, quint16 port)
{
    if (data.isEmpty())
        return;
    emit bytesReady(data, peer, port);
    if (m_view)
        m_view->appendTraffic(true, m_showSend, m_paused, prefixFor(true, peer, port), data,
                              m_followBottom, breakBeforeRecord());
}

bool AssistChannel::breakBeforeRecord() const
{
    // 串口只看时间和显示发送。网络的方向、地址没勾时保持 false。
    return m_showTimestamp || m_showSend || m_showDirection || m_showAddress;
}

void AssistChannel::saveReceive(const QByteArray &data)
{
    if (!m_autoSave || data.isEmpty())
        return;
    if (!openFile())
        return;
    // 只写这一包原始字节，不加时间戳和换行。
    m_file->write(data);
    m_pending += data.size();
    if (m_pending >= 64 * 1024) {
        flushFile();
        return;
    }
    if (!m_flushTimer->isActive())
        m_flushTimer->start(200);
}

bool AssistChannel::openFile()
{
    if (m_file && m_file->isOpen() && m_file->fileName() == m_path)
        return true;
    closeFile();
    m_file = new QFile(m_path, this);
    if (m_file->open(QIODevice::WriteOnly | QIODevice::Append))
        return true;
    const QString path = m_path;
    closeFile();
    m_autoSave = false;
    emit autoSaveFailed(path);
    return false;
}

void AssistChannel::closeFile()
{
    delete m_file;
    m_file = nullptr;
    m_pending = 0;
}

void AssistChannel::flushFile()
{
    if (m_file && m_pending > 0)
        m_file->flush();
    m_pending = 0;
}
