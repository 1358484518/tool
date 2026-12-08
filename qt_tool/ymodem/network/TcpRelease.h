#ifndef TCPRELEASE_H
#define TCPRELEASE_H

class QAbstractSocket;

/** 立刻关掉 TCP 套接字并把本地端口交还给系统。关闭、断开、重连换套接字之前调用。 */
void tcpReleaseNow(QAbstractSocket *socket);

#endif
