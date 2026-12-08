#include "NetworkWorker.h"

#include <QHostInfo>

static const int kRxHoldMs = 16;                 // 和串口 readBufferTimeoutMs 一样
static const int kRxHoldMaxBytes = 256 * 1024;   // 和串口接收缓冲上限一样，满了先交出去

NetworkWorker::NetworkWorker(QObject *parent)
    : IoSource(parent)
{
    m_rxHoldTimer = new QTimer(this);
    m_rxHoldTimer->setSingleShot(true);
    connect(m_rxHoldTimer, &QTimer::timeout, this, &NetworkWorker::flushRxHold);
}

NetworkWorker::~NetworkWorker()
{
    flushRxHold();
    cleanupCurrentNet();
}

void NetworkWorker::slotOpenNetwork(NetProtocol proto, QString localIp, quint16 localPort)
{
    cleanupCurrentNet();
    m_currentProto = proto;
    m_bindAddress = QHostAddress(localIp);
    m_bindPort = localPort;
    QHostAddress bindAddr = m_bindAddress;

    if (proto == NetProtocol::TcpServer) {
        m_tcpServer = new QTcpServerManager(this);
        TcpServerConfig cfg;
        cfg.listenAddress = bindAddr;
        cfg.listenPort = localPort;

        connect(m_tcpServer, &QTcpServerManager::clientConnected, this, &NetworkWorker::onTcpServerClientConnected);
        connect(m_tcpServer, &QTcpServerManager::clientDisconnected, this, &NetworkWorker::onTcpServerClientDisconnected);
        connect(m_tcpServer, &QTcpServerManager::clientDataReceived, this, &NetworkWorker::onTcpServerData);
        connect(m_tcpServer, &QTcpServerManager::errorOccurred, this, &NetworkWorker::onTcpServerError);
        connect(m_tcpServer, &QTcpServerManager::stateChanged, this, &NetworkWorker::onTcpServerState);

        m_tcpServer->start(cfg);
        emit sigClientCount(0);
    }
    else if (proto == NetProtocol::TcpClient) {
        // TCP客户端对象复用，打开时创建，关闭/切换协议才销毁，连接/断开只调用start/stop
        m_tcpClient = new QTcpSocketManager(this);
        TcpConfig cfg;
        cfg.bindAddress = bindAddr;
        cfg.bindPort = localPort;

        connect(m_tcpClient, &QTcpSocketManager::connected, this, &NetworkWorker::onTcpClientConnected);
        connect(m_tcpClient, &QTcpSocketManager::disconnected, this, &NetworkWorker::onTcpClientDisconnected);
        connect(m_tcpClient, &QTcpSocketManager::dataReceived, this, &NetworkWorker::onTcpClientData);
        connect(m_tcpClient, &QTcpSocketManager::errorOccurred, this, &NetworkWorker::onTcpClientError);
        connect(m_tcpClient, &QTcpSocketManager::stateChanged, this, &NetworkWorker::onTcpClientState);
    }
    else if (proto == NetProtocol::Udp) {
        m_udp = new QUdpSocketManager(this);
        UdpConfig cfg;
        cfg.bindAddress = bindAddr;
        cfg.listenPort = localPort;

        connect(m_udp, &QUdpSocketManager::datagramReceived, this, &NetworkWorker::onUdpDatagram);
        connect(m_udp, &QUdpSocketManager::errorOccurred, this, &NetworkWorker::onUdpError);
        connect(m_udp, &QUdpSocketManager::stateChanged, this, &NetworkWorker::onUdpState);
        connect(m_udp, &QUdpSocketManager::remoteHostAdded, this, &NetworkWorker::onUdpHostAdded);
        connect(m_udp, &QUdpSocketManager::remoteHostRemoved, this, &NetworkWorker::onUdpHostRemoved);

        m_udp->start(cfg);
        emit sigStateText("UDP Listening");
    }
}

void NetworkWorker::slotCloseNetwork()
{
    flushRxHold();
    cleanupCurrentNet();
    m_currentProto = static_cast<NetProtocol>(-1);
    emit sigStateText("Closed");
    emit sigClientCount(0);
}

void NetworkWorker::slotTcpConnect(QString remoteIp, quint16 remotePort)
{
    if (m_currentProto != NetProtocol::TcpClient || !m_tcpClient) return;
    TcpConfig cfg = m_tcpClient->currentConfig();
    cfg.remoteHost = remoteIp.trimmed();
    cfg.remoteAddress = QHostAddress(cfg.remoteHost);
    cfg.remotePort = remotePort;
    cfg.bindAddress = m_bindAddress;
    cfg.bindPort = m_bindPort;
    m_tcpClient->start(cfg);
}

void NetworkWorker::slotTcpDisconnect()
{
    if (m_currentProto != NetProtocol::TcpClient || !m_tcpClient) return;
    // 仅断开连接，不销毁对象，下次连接直接复用
    m_tcpClient->stop();
}

void NetworkWorker::slotSendData(QByteArray data, QString remoteIp, quint16 remotePort)
{
    IoPacket packet = IoPacket::fromBytes(data);
    packet.peer = remoteIp;
    packet.port = remotePort;
    if (m_currentProto == NetProtocol::TcpServer)
        packet.channel = IoPacket::TcpServer;
    else if (m_currentProto == NetProtocol::TcpClient)
        packet.channel = IoPacket::TcpClient;
    else if (m_currentProto == NetProtocol::Udp)
        packet.channel = IoPacket::Udp;
    sendIoData(packet);
}

bool NetworkWorker::writeIoData(const IoPacket &packet)
{
    if (packet.data.isEmpty())
        return false;

    const QString remoteIp = packet.peer;
    const quint16 remotePort = packet.port;

    if (m_currentProto == NetProtocol::TcpServer && m_tcpServer) {
        if (remoteIp.isEmpty() || remotePort == 0)
            m_tcpServer->broadcast(packet.data);
        else
            sendToTcpClient(packet.data, remoteIp, remotePort);
        return true;
    }
    if (m_currentProto == NetProtocol::TcpClient && m_tcpClient) {
        m_tcpClient->send(packet.data);
        return true;
    }
    if (m_currentProto == NetProtocol::Udp && m_udp) {
        if (remoteIp.isEmpty()) {
            m_udp->broadcast(packet.data, remotePort);
            return true;
        }
        QHostAddress addr(remoteIp);
        if (addr.isNull()) {
            const QHostInfo info = QHostInfo::fromName(remoteIp);
            if (info.addresses().isEmpty()) {
                emit sigError(QStringLiteral("Cannot resolve host %1").arg(remoteIp));
                return false;
            }
            addr = info.addresses().first();
            for (const QHostAddress &item : info.addresses()) {
                if (item.protocol() == QAbstractSocket::IPv4Protocol) {
                    addr = item;
                    break;
                }
            }
        }
        m_udp->sendTo(packet.data, addr, remotePort);
        return true;
    }
    return false;
}

void NetworkWorker::emitPayload(IoPacket::Channel channel, const QByteArray &data,
                                const QString &peer, quint16 port)
{
    emit sigRecvData(data, peer, port);
    emitIoData(IoPacket::fromNetwork(channel, data, peer, port));
}

void NetworkWorker::holdTcpPayload(IoPacket::Channel channel, const QByteArray &data,
                                   const QString &peer, quint16 port)
{
    const QString key = peer + QLatin1Char(':') + QString::number(port);
    RxHold &hold = m_rxHold[key];
    if (hold.data.isEmpty()) {
        hold.channel = channel;
        hold.peer = peer;
        hold.port = port;
    }
    hold.data.append(data);
    if (hold.data.size() >= kRxHoldMaxBytes) {
        const RxHold ready = hold;
        m_rxHold.remove(key);
        emitPayload(ready.channel, ready.data, ready.peer, ready.port);
        return;
    }
    // 已经在等这次打包就不要重新计时。连续来数据时，重开定时器会一直等不到空档。
    if (!m_rxHoldTimer->isActive())
        m_rxHoldTimer->start(kRxHoldMs);
}

void NetworkWorker::flushRxHold()
{
    const QHash<QString, RxHold> pending = m_rxHold;
    m_rxHold.clear();
    for (auto it = pending.constBegin(); it != pending.constEnd(); ++it) {
        if (!it->data.isEmpty())
            emitPayload(it->channel, it->data, it->peer, it->port);
    }
}

void NetworkWorker::forwardPayload(IoPacket::Channel channel, const QByteArray &data,
                                  const QString &peer, quint16 port)
{
    if (data.isEmpty())
        return;
    // UDP 一包就是一条。TCP 是字节流，和串口一样先粘 16 毫秒再交给界面。
    if (channel == IoPacket::Udp)
        emitPayload(channel, data, peer, port);
    else
        holdTcpPayload(channel, data, peer, port);
}

void NetworkWorker::sendToTcpClient(const QByteArray &data, const QString &remoteIp, quint16 remotePort)
{
    for (const TcpClientInfo &info : m_tcpServer->clients()) {
        if (info.peerAddress.toString() == remoteIp && info.peerPort == remotePort) {
            m_tcpServer->sendToClient(info.connId, data);
            return;
        }
    }
    emit sigError(QStringLiteral("Client not found %1:%2").arg(remoteIp).arg(remotePort));
}

void NetworkWorker::cleanupCurrentNet()
{
    if (m_tcpServer) {
        m_tcpServer->blockSignals(true);
        disconnect(m_tcpServer, nullptr, this, nullptr);
        m_tcpServer->stop();
        delete m_tcpServer;
        m_tcpServer = nullptr;
    }
    if (m_tcpClient) {
        m_tcpClient->blockSignals(true);
        disconnect(m_tcpClient, nullptr, this, nullptr);
        m_tcpClient->stop();
        delete m_tcpClient;
        m_tcpClient = nullptr;
    }
    if (m_udp) {
        m_udp->blockSignals(true);
        disconnect(m_udp, nullptr, this, nullptr);
        m_udp->stop();
        delete m_udp;
        m_udp = nullptr;
    }
}

// ------------------------------ 信号转发（全部加空指针保护） ------------------------------
// TCP服务端
void NetworkWorker::onTcpServerClientConnected(const TcpClientInfo &client)
{
    if (!m_tcpServer) return; // 空指针保护，防止残留信号
    emit sigClientConnected(client.peerAddress.toString(), client.peerPort);
    emit sigClientCount(m_tcpServer->clients().size());
}

void NetworkWorker::onTcpServerClientDisconnected(const TcpClientInfo &client)
{
    if (!m_tcpServer) return;
    flushRxHold();
    emit sigClientDisconnected(client.peerAddress.toString(), client.peerPort);
    emit sigClientCount(m_tcpServer->clients().size());
}

void NetworkWorker::onTcpServerData(ClientConnId id, const QByteArray &data)
{
    if (!m_tcpServer) return;
    for (const TcpClientInfo &info : m_tcpServer->clients()) {
        if (info.connId == id) {
            forwardPayload(IoPacket::TcpServer, data, info.peerAddress.toString(), info.peerPort);
            break;
        }
    }
}

void NetworkWorker::onTcpServerError(QTcpServerManager::Error err, const QString &errStr)
{
    Q_UNUSED(err)
    emit sigError(errStr);
}

void NetworkWorker::onTcpServerState(QTcpServerManager::State state)
{
    if (state == QTcpServerManager::Listening) emit sigStateText("TCP Server Listening");
    else if (state == QTcpServerManager::Reconnecting) emit sigStateText("Listen failed, reconnecting...");
}

// TCP客户端
void NetworkWorker::onTcpClientConnected()
{
    if (!m_tcpClient) return;
    emit sigTcpConnected(m_tcpClient->localPort());
}

void NetworkWorker::onTcpClientDisconnected()
{
    if (!m_tcpClient) return;
    flushRxHold();
    emit sigTcpDisconnected();
}

void NetworkWorker::onTcpClientData(const QByteArray &data)
{
    if (!m_tcpClient) return;
    QString peer = m_tcpClient->currentConfig().remoteHost;
    if (peer.isEmpty())
        peer = m_tcpClient->remoteAddress().toString();
    forwardPayload(IoPacket::TcpClient, data, peer, m_tcpClient->remotePort());
}

void NetworkWorker::onTcpClientError(QTcpSocketManager::Error err, const QString &errStr)
{
    if (err == QTcpSocketManager::BindError)
        emit sigError(QStringLiteral("Port error"));
    else
        emit sigError(errStr);
}

void NetworkWorker::onTcpClientState(QTcpSocketManager::State state)
{
    if (state == QTcpSocketManager::Connecting) emit sigStateText("Connecting...");
    else if (state == QTcpSocketManager::Connected) emit sigStateText("Connected");
    else if (state == QTcpSocketManager::Reconnecting) emit sigStateText("Reconnecting...");
}

// UDP
void NetworkWorker::onUdpDatagram(const UdpDatagram &dg)
{
    if (!m_udp) return;
    forwardPayload(IoPacket::Udp, dg.data, dg.host.toString(), dg.port);
}

void NetworkWorker::onUdpError(QUdpSocketManager::Error err, const QString &errStr)
{
    Q_UNUSED(err)
    emit sigError(errStr);
}

void NetworkWorker::onUdpState(QUdpSocketManager::State state)
{
    if (state == QUdpSocketManager::Running) emit sigStateText("UDP Listening");
    else if (state == QUdpSocketManager::Reconnecting) emit sigStateText("Bind failed, reconnecting...");
}

void NetworkWorker::onUdpHostAdded(const RemoteHost &host)
{
    if (!m_udp) return;
    emit sigClientConnected(host.address.toString(), host.port);
}

void NetworkWorker::onUdpHostRemoved(const RemoteHost &host)
{
    if (!m_udp) return;
    emit sigClientDisconnected(host.address.toString(), host.port);
}

