#ifndef FWMPV1_H
#define FWMPV1_H

#include <QByteArray>
#include <QString>

/** 写进每个内层 V1 头的产品字段。 */
struct FwmpTarget
{
    quint8 family = 0;
    quint8 customer = 0;
    quint16 model = 0;
};

/** 一个 V1 拆开后的内容。没有的那一侧 bytes 为空。 */
struct FwmpV1Parts
{
    bool secc = false;
    quint8 type = 0;
    QByteArray secure;
    QByteArray nonSecure;
    FwmpTarget target;
};

QByteArray fwmpLegacyHeader(const QByteArray &payload, quint8 imageType, quint8 target);  // 「签名打包」原来的 64 字节头
QByteArray fwmpBuildV1(bool secc, const QByteArray &secure, const QByteArray &nonSecure, const FwmpTarget &target, QString *error);  // 按说明文档组一个内层 V1
QString fwmpVerifyV1(const QByteArray &file, FwmpV1Parts *parts);  // 空字符串表示头、摘要和两侧签名 BIN 都合法

#endif
