#ifndef FWMPDEFLATE_H
#define FWMPDEFLATE_H

#include <QByteArray>
#include <QString>
#include <QtGlobal>

QByteArray fwmpDeflateRaw(const QByteArray &plain, QString *error);  // raw DEFLATE，窗口 12，等级 9
QString fwmpInflateRaw(const QByteArray &compressed, int expected, QByteArray *plain);  // 必须正好解出 expected 字节且流被用完
quint32 fwmpCrc32(const QByteArray &data);  // IEEE CRC32，和 zlib.crc32 相同

#endif
