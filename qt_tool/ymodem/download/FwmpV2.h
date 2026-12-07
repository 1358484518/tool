#ifndef FWMPV2_H
#define FWMPV2_H

#include "FwmpV1.h"

#include <QByteArray>
#include <QString>

/** 外层 V2 的四段输入。空的 QByteArray 表示这一段不写。 */
struct FwmpV2Parts
{
    QByteArray seccSecure;
    QByteArray seccNonSecure;
    QByteArray ccuSecure;
    QByteArray ccuNonSecure;
    FwmpTarget target;
};

QByteArray fwmpBuildV2(const FwmpV2Parts &parts, QString *detail, QString *error);  // 组包、压缩、补 FF、写摘要和 CRC。detail 是 txt 正文
QString fwmpVerifyV2(const QByteArray &file, FwmpV2Parts *parts);  // 按说明文档把 V2 再解析一遍

#endif
