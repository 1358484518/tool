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

#ifndef QURLINFO_H
#define QURLINFO_H

#include <QtCore/qdatetime.h>
#include <QtCore/qstring.h>
#include <QtCore/qiodevice.h>
#include <QtCore/qurl.h>

QT_BEGIN_NAMESPACE

class QUrlInfoPrivate;

/** FTP 目录里的一项：名字、权限、大小和时间。 */
class QUrlInfo
{
public:
    enum PermissionSpec {
        ReadOwner = 00400, WriteOwner = 00200, ExeOwner = 00100,
        ReadGroup = 00040, WriteGroup = 00020, ExeGroup = 00010,
        ReadOther = 00004, WriteOther = 00002, ExeOther = 00001 };

    QUrlInfo();                 // 空项，isValid 为假
    QUrlInfo(const QUrlInfo &ui);  // 拷贝
    /** 用文件名和属性构造一项。 */
    QUrlInfo(const QString &name, int permissions, const QString &owner,
             const QString &group, qint64 size, const QDateTime &lastModified,
             const QDateTime &lastRead, bool isDir, bool isFile, bool isSymLink,
             bool isWritable, bool isReadable, bool isExecutable);
    /** 用 URL 和属性构造一项。 */
    QUrlInfo(const QUrl &url, int permissions, const QString &owner,
             const QString &group, qint64 size, const QDateTime &lastModified,
             const QDateTime &lastRead, bool isDir, bool isFile, bool isSymLink,
             bool isWritable, bool isReadable, bool isExecutable);
    QUrlInfo &operator=(const QUrlInfo &ui);  // 赋值
    virtual ~QUrlInfo();                      // 释放私有数据

    virtual void setName(const QString &name);  // 文件名
    virtual void setDir(bool b);                 // 是否目录
    virtual void setFile(bool b);                // 是否普通文件
    virtual void setSymLink(bool b);             // 是否符号链接
    virtual void setOwner(const QString &s);     // 所有者
    virtual void setGroup(const QString &s);     // 所属组
    virtual void setSize(qint64 size);           // 字节数
    virtual void setWritable(bool b);            // 当前用户可否写
    virtual void setReadable(bool b);            // 当前用户可否读
    virtual void setPermissions(int p);          // Unix 权限位
    virtual void setLastModified(const QDateTime &dt);  // 修改时间
    void setLastRead(const QDateTime &dt);       // 读取时间

    bool isValid() const;  // 是否已经填过名字

    QString name() const;                 // 文件名
    int permissions() const;              // Unix 权限位
    QString owner() const;                // 所有者
    QString group() const;                // 所属组
    qint64 size() const;                  // 字节数
    QDateTime lastModified() const;       // 修改时间
    QDateTime lastRead() const;           // 读取时间
    bool isDir() const;                   // 是否目录
    bool isFile() const;                  // 是否普通文件
    bool isSymLink() const;               // 是否符号链接
    bool isWritable() const;              // 当前用户可否写
    bool isReadable() const;              // 当前用户可否读
    bool isExecutable() const;            // 当前用户可否执行

    static bool greaterThan(const QUrlInfo &i1, const QUrlInfo &i2,
                             int sortBy);  // 按 sortBy 比较，i1 更大
    static bool lessThan(const QUrlInfo &i1, const QUrlInfo &i2,
                          int sortBy);     // 按 sortBy 比较，i1 更小
    static bool equal(const QUrlInfo &i1, const QUrlInfo &i2,
                       int sortBy);        // 按 sortBy 比较是否相等

    bool operator==(const QUrlInfo &i) const;
    inline bool operator!=(const QUrlInfo &i) const
    { return !operator==(i); }

private:
    QUrlInfoPrivate *d;
};

QT_END_NAMESPACE

#endif // QURLINFO_H
