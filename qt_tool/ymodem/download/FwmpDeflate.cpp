#include "FwmpDeflate.h"

#include <QtZlib/zlib.h>

#include <QObject>

#include <string.h>

namespace {

/** 把 zlib 的初始化或结束错误写成一句英文源文。 */
QString zlibError(int code)
{
    return QObject::tr("Compression failed, code %1").arg(code);
}

} // namespace

QByteArray fwmpDeflateRaw(const QByteArray &plain, QString *error)
{
    if (plain.isEmpty()) {
        if (error)
            *error = QObject::tr("Compression failed, code %1").arg(0);
        return QByteArray();
    }
    z_stream stream;
    memset(&stream, 0, sizeof(stream));
    const int init = deflateInit2(&stream, 9, Z_DEFLATED, -12, 8, Z_DEFAULT_STRATEGY);
    if (init != Z_OK) {
        if (error)
            *error = zlibError(init);
        return QByteArray();
    }
    QByteArray out(int(deflateBound(&stream, uLong(plain.size()))), 0);
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(plain.constData()));
    stream.avail_in = uInt(plain.size());
    stream.next_out = reinterpret_cast<Bytef *>(out.data());
    stream.avail_out = uInt(out.size());
    const int ret = deflate(&stream, Z_FINISH);
    const int produced = int(stream.total_out);
    deflateEnd(&stream);
    if (ret != Z_STREAM_END) {
        if (error)
            *error = zlibError(ret);
        return QByteArray();
    }
    out.resize(produced);
    return out;
}

QString fwmpInflateRaw(const QByteArray &compressed, int expected, QByteArray *plain)
{
    if (expected <= 0 || compressed.isEmpty())
        return QObject::tr("DEFLATE output length does not match.");
    z_stream stream;
    memset(&stream, 0, sizeof(stream));
    const int init = inflateInit2(&stream, -12);
    if (init != Z_OK)
        return zlibError(init);
    QByteArray out(expected, 0);
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.constData()));
    stream.avail_in = uInt(compressed.size());
    stream.next_out = reinterpret_cast<Bytef *>(out.data());
    stream.avail_out = uInt(out.size());
    const int ret = inflate(&stream, Z_FINISH);
    const bool ok = ret == Z_STREAM_END
        && stream.total_in == uLong(compressed.size())
        && stream.total_out == uLong(expected);
    inflateEnd(&stream);
    if (!ok)
        return QObject::tr("DEFLATE output length does not match.");
    if (plain)
        *plain = out;
    return QString();
}

quint32 fwmpCrc32(const QByteArray &data)
{
    const uLong value = crc32(0L, reinterpret_cast<const Bytef *>(data.constData()), uInt(data.size()));
    return quint32(value);
}
