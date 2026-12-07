#include "FwmpV1.h"

#include "FwmpSign.h"

#include <QCryptographicHash>
#include <QObject>

namespace {

const int kSecureSize = 524288;
const int kNonSecureSize = 1048576;

/** 把一个字节写进已经分配好的头。 */
void put8(QByteArray &bytes, int offset, int value)
{
    bytes[offset] = char(value & 0xff);
}

/** 把一个小端 16 位整数写进已经分配好的头。 */
void put16(QByteArray &bytes, int offset, int value)
{
    bytes[offset] = char(value & 0xff);
    bytes[offset + 1] = char((value >> 8) & 0xff);
}

/** 把一个小端 32 位整数写进已经分配好的头。 */
void put32(QByteArray &bytes, int offset, quint32 value)
{
    for (int i = 0; i < 4; ++i)
        bytes[offset + i] = char((value >> (8 * i)) & 0xff);
}

/** 读一个小端 16 位整数。越界返回 false。 */
bool get16(const QByteArray &bytes, int offset, quint16 *out)
{
    if (!out || offset < 0 || offset + 1 >= bytes.size())
        return false;
    *out = quint16(quint8(bytes.at(offset))) | (quint16(quint8(bytes.at(offset + 1))) << 8);
    return true;
}

/** 读一个小端 32 位整数。越界返回 false。 */
bool get32(const QByteArray &bytes, int offset, quint32 *out)
{
    quint16 lo = 0;
    quint16 hi = 0;
    if (!get16(bytes, offset, &lo) || !get16(bytes, offset + 2, &hi))
        return false;
    *out = quint32(lo) | (quint32(hi) << 16);
    return true;
}

/** 按类型取出正文里的 S 和 NS。长度不对返回 false。 */
bool splitBody(quint8 type, const QByteArray &body, QByteArray *secure, QByteArray *nonSecure)
{
    if (type == 1 && body.size() == kSecureSize) {
        *secure = body;
        nonSecure->clear();
        return true;
    }
    if (type == 0 && body.size() == kNonSecureSize) {
        secure->clear();
        *nonSecure = body;
        return true;
    }
    if (type == 5 && body.size() == kSecureSize + kNonSecureSize) {
        *secure = body.left(kSecureSize);
        *nonSecure = body.mid(kSecureSize);
        return true;
    }
    return false;
}

} // namespace

QByteArray fwmpLegacyHeader(const QByteArray &payload, quint8 imageType, quint8 target)
{
    const QByteArray hash = QCryptographicHash::hash(payload, QCryptographicHash::Sha256);
    QByteArray header(64, 0);
    header.replace(0, 4, "FWMP");
    put8(header, 4, 1);
    put16(header, 5, 64);
    put8(header, 8, imageType);
    put8(header, 14, target);
    put32(header, 20, quint32(payload.size()));
    header.replace(24, hash.size(), hash);
    return header;
}

QByteArray fwmpBuildV1(bool secc, const QByteArray &secure, const QByteArray &nonSecure, const FwmpTarget &target, QString *error)
{
    const bool hasSecure = !secure.isEmpty();
    const bool hasNonSecure = !nonSecure.isEmpty();
    if (hasSecure == hasNonSecure && !hasSecure) {
        if (error)
            *error = QObject::tr("At least one image must be selected.");
        return QByteArray();
    }
    if (hasSecure && secure.size() != kSecureSize) {
        if (error)
            *error = QObject::tr("Signed image length is %1 bytes, expected %2.").arg(secure.size()).arg(kSecureSize);
        return QByteArray();
    }
    if (hasNonSecure && nonSecure.size() != kNonSecureSize) {
        if (error)
            *error = QObject::tr("Signed image length is %1 bytes, expected %2.").arg(nonSecure.size()).arg(kNonSecureSize);
        return QByteArray();
    }
    const quint8 type = hasSecure && hasNonSecure ? 5 : (hasSecure ? 1 : 0);
    const QByteArray primary = hasNonSecure ? nonSecure : secure;
    QByteArray body;
    if (hasSecure)
        body.append(secure);
    if (hasNonSecure)
        body.append(nonSecure);
    const QByteArray hash = QCryptographicHash::hash(body, QCryptographicHash::Sha256);
    QByteArray header(64, 0);
    header.replace(0, 4, "FWMP");
    put8(header, 4, 1);
    put16(header, 5, 64);
    put8(header, 8, type);
    put8(header, 9, secc ? 1 : 0);
    put8(header, 10, target.family);
    put8(header, 11, target.customer);
    put16(header, 12, target.model);
    put8(header, 14, type == 5 ? 2 : type);
    put8(header, 16, quint8(primary.at(20)));
    put8(header, 17, quint8(primary.at(21)));
    put8(header, 18, quint8(primary.at(22)));
    put8(header, 19, quint8(primary.at(24)));
    put32(header, 20, quint32(body.size()));
    header.replace(24, hash.size(), hash);
    header.append(body);
    return header;
}

QString fwmpVerifyV1(const QByteArray &file, FwmpV1Parts *parts)
{
    if (file.size() < 64 || !file.startsWith("FWMP") || quint8(file.at(4)) != 1)
        return QObject::tr("FWMP does not follow the package rules.");
    quint16 headerSize = 0;
    quint32 bodySize = 0;
    if (!get16(file, 5, &headerSize) || headerSize != 64 || quint8(file.at(7)) != 0
        || !get32(file, 20, &bodySize) || int(headerSize) + int(bodySize) != file.size())
        return QObject::tr("FWMP does not follow the package rules.");
    const quint8 type = quint8(file.at(8));
    const quint8 board = quint8(file.at(9));
    const quint8 partition = quint8(file.at(14));
    const quint8 expectPartition = type == 5 ? 2 : type;
    if (board > 1 || (type != 0 && type != 1 && type != 5) || partition != expectPartition)
        return QObject::tr("FWMP does not follow the package rules.");
    const QByteArray body = file.mid(64);
    if (QCryptographicHash::hash(body, QCryptographicHash::Sha256) != file.mid(24, 32))
        return QObject::tr("FWMP does not follow the package rules.");
    QByteArray secure;
    QByteArray nonSecure;
    if (!splitBody(type, body, &secure, &nonSecure))
        return QObject::tr("FWMP does not follow the package rules.");
    if (!secure.isEmpty()) {
        const FwmpImageCheck check = fwmpCheckImage(secure, kSecureSize);
        if (check.kind != FwmpImageKind::Signed)
            return check.error.isEmpty() ? QObject::tr("FWMP does not follow the package rules.") : check.error;
    }
    if (!nonSecure.isEmpty()) {
        const FwmpImageCheck check = fwmpCheckImage(nonSecure, kNonSecureSize);
        if (check.kind != FwmpImageKind::Signed)
            return check.error.isEmpty() ? QObject::tr("FWMP does not follow the package rules.") : check.error;
    }
    if (!parts)
        return QString();
    parts->secc = board == 1;
    parts->type = type;
    parts->secure = secure;
    parts->nonSecure = nonSecure;
    quint16 model = 0;
    get16(file, 12, &model);
    parts->target.family = quint8(file.at(10));
    parts->target.customer = quint8(file.at(11));
    parts->target.model = model;
    return QString();
}
