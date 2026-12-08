/****************************************************************************
**
** Copyright (C) 2012 Digia Plc and/or its subsidiary(-ies).
** Contact: http://www.qt-project.org/legal
**
** This file is part of the QtNetwork module of the Qt Toolkit.
**
** $QT_BEGIN_LICENSE:LGPL$
** Commercial License Usage
** Licensees holding valid commercial Qt licenses may use this file in
** accordance with the commercial license agreement provided with the
** Software or, alternatively, in accordance with the terms contained in
** a written agreement between you and Digia.  For licensing terms and
** conditions see http://qt.digia.com/licensing.  For further information
** use the contact form at http://qt.digia.com/contact-us.
**
** GNU Lesser General Public License Usage
** Alternatively, this file may be used under the terms of the GNU Lesser
** General Public License version 2.1 as published by the Free Software
** Foundation and appearing in the file LICENSE.LGPL included in the
** packaging of this file.  Please review the following information to
** ensure the GNU Lesser General Public License version 2.1 requirements
** will be met: http://www.gnu.org/licenses/old-licenses/lgpl-2.1.html.
**
** In addition, as a special exception, Digia gives you certain additional
** rights.  These rights are described in the Digia Qt LGPL Exception
** version 1.1, included in the file LGPL_EXCEPTION.txt in this package.
**
** GNU General Public License Usage
** Alternatively, this file may be used under the terms of the GNU
** General Public License version 3.0 as published by the Free Software
** Foundation and appearing in the file LICENSE.GPL included in the
** packaging of this file.  Please review the following information to
** ensure the GNU General Public License version 3.0 requirements will be
** met: http://www.gnu.org/copyleft/gpl.html.
**
**
** $QT_END_LICENSE$
**
****************************************************************************/

#ifndef QFTP_H
#define QFTP_H

#include <QtCore/qstring.h>
#include <QtCore/qbytearray.h>
#include <QtCore/qiodevice.h>
#include <QtCore/qobject.h>
#include <QtCore/qscopedpointer.h>
#include "qurlinfo.h"

QT_BEGIN_NAMESPACE

class QFtpPrivate;

class QFtp : public QObject
{
    Q_OBJECT

public:
    explicit QFtp(QObject *parent = 0);  // FTP 客户端
    virtual ~QFtp();                     // 关掉控制连接

    enum State {
        Unconnected,
        HostLookup,
        Connecting,
        Connected,
        LoggedIn,
        Closing
    };
    enum Error {
        NoError,
        UnknownError,
        HostNotFound,
        ConnectionRefused,
        NotConnected
    };
    enum Command {
        None,
        SetTransferMode,
        SetProxy,
        ConnectToHost,
        Login,
        Close,
        List,
        Cd,
        Get,
        Put,
        Remove,
        Mkdir,
        Rmdir,
        Rename,
        RawCommand
    };
    enum TransferMode {
        Active,
        Passive
    };
    enum TransferType {
        Binary,
        Ascii
    };

    int setProxy(const QString &host, quint16 port);  // 设置代理，返回命令号
    int connectToHost(const QString &host, quint16 port=21);  // 连接服务器
    int login(const QString &user = QString(), const QString &password = QString());  // 登录
    int close();  // 断开
    int setTransferMode(TransferMode mode);  // 主动或被动
    int list(const QString &dir = QString());  // 列目录
    int cd(const QString &dir);  // 切换目录
    int get(const QString &file, QIODevice *dev=0, TransferType type = Binary);  // 下载到设备
    int put(const QByteArray &data, const QString &file, TransferType type = Binary);  // 上传内存数据
    int put(QIODevice *dev, const QString &file, TransferType type = Binary);  // 上传设备内容
    int remove(const QString &file);  // 删除文件
    int mkdir(const QString &dir);    // 建目录
    int rmdir(const QString &dir);    // 删目录
    int rename(const QString &oldname, const QString &newname);  // 改名

    int rawCommand(const QString &command);  // 发送一条原始 FTP 命令

    qint64 bytesAvailable() const;  // 已下载、还没读走的字节数
    qint64 read(char *data, qint64 maxlen);  // 读走已下载的数据
    QByteArray readAll();  // 读走全部已下载数据

    int currentId() const;  // 正在执行的命令号
    QIODevice* currentDevice() const;  // 当前传输用的设备
    Command currentCommand() const;    // 正在执行的命令种类
    bool hasPendingCommands() const;   // 队列里还有命令
    void clearPendingCommands();       // 丢掉还没开始的命令

    State state() const;  // 连接状态

    Error error() const;           // 最近一次错误
    QString errorString() const;   // 最近一次错误文字

public Q_SLOTS:
    void abort();  // 中止当前传输和排队命令

Q_SIGNALS:
    void stateChanged(int);  // 连接状态变化
    void listInfo(const QUrlInfo&);  // 列出一个目录项
    void readyRead();  // 下载数据可读
    void dataTransferProgress(qint64, qint64);  // 已传字节和总字节
    void rawCommandReply(int, const QString&);  // 原始命令的应答码和文字

    void commandStarted(int);          // 一条命令开始，参数是命令号
    void commandFinished(int, bool);   // 一条命令结束，第二参数为真表示出错
    void done(bool);                   // 队列清空。参数为真表示最后一条出错

private:
    Q_DISABLE_COPY(QFtp)
    QScopedPointer<QFtpPrivate> d;

private Q_SLOTS:
    // 这些槽在 cpp 里转到 QFtpPrivate。不能用 Q_PRIVATE_SLOT，否则 moc 单独编译时那个类还不完整。
    void _q_startNextCommand();                 // 执行下一条排队命令
    void _q_piFinished(const QString &text);    // 控制连接一条命令结束
    void _q_piError(int error, const QString &text);  // 控制连接出错
    void _q_piConnectState(int state);          // 控制连接状态变了
    void _q_piFtpReply(int code, const QString &text);  // 收到一条 FTP 应答
};

QT_END_NAMESPACE

#endif // QFTP_H
