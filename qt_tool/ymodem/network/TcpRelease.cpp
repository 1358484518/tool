#include <QtGlobal>

#ifdef Q_OS_WIN
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

#include "TcpRelease.h"

#include <QAbstractSocket>

void tcpReleaseNow(QAbstractSocket *socket)
{
    if (!socket)
        return;

    // Qt 5.14 的 setSocketOption 没有 SO_LINGER。不设成 0 的话，abort 仍会让端口进 TIME_WAIT。
    const qintptr fd = socket->socketDescriptor();
    if (fd != -1) {
        struct linger lin;
        lin.l_onoff = 1;
        lin.l_linger = 0;
#ifdef Q_OS_WIN
        ::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_LINGER,
                     reinterpret_cast<const char *>(&lin), static_cast<int>(sizeof(lin)));
#else
        ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_LINGER,
                     &lin, static_cast<socklen_t>(sizeof(lin)));
#endif
    }
    if (socket->state() != QAbstractSocket::UnconnectedState)
        socket->abort();
}
