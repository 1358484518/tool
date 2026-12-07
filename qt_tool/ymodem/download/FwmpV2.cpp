#include "FwmpV2.h"

#include "FwmpDeflate.h"
#include "FwmpSign.h"

#include <QCryptographicHash>
#include <QObject>

namespace {

const int kFrontLimit = 1044480;
const int kBackLimit = 524288;

/** 压缩长度按 4 KiB 向上取整。0 仍然是 0。 */
int align4k(int size)
{
    if (size <= 0)
        return 0;
    return (size + 4095) & ~4095;
}

/** 写一个字节。 */
void put8(QByteArray &bytes, int offset, int value)
{
    bytes[offset] = char(value & 0xff);
}

/** 写一个小端 16 位整数。 */
void put16(QByteArray &bytes, int offset, int value)
{
    bytes[offset] = char(value & 0xff);
    bytes[offset + 1] = char((value >> 8) & 0xff);
}

/** 写一个小端 32 位整数。 */
void put32(QByteArray &bytes, int offset, quint32 value)
{
    for (int i = 0; i < 4; ++i)
        bytes[offset + i] = char((value >> (8 * i)) & 0xff);
}

/** 读一个小端 16 位整数。 */
bool get16(const QByteArray &bytes, int offset, quint16 *out)
{
    if (!out || offset < 0 || offset + 1 >= bytes.size())
        return false;
    *out = quint16(quint8(bytes.at(offset))) | (quint16(quint8(bytes.at(offset + 1))) << 8);
    return true;
}

/** 读一个小端 32 位整数。 */
bool get32(const QByteArray &bytes, int offset, quint32 *out)
{
    quint16 lo = 0;
    quint16 hi = 0;
    if (!get16(bytes, offset, &lo) || !get16(bytes, offset + 2, &hi))
        return false;
    *out = quint32(lo) | (quint32(hi) << 16);
    return true;
}

/** 有 S、有 NS、两个都有，对应类型 1、0、5。都没有则 255。 */
int sectionType(const QByteArray &secure, const QByteArray &nonSecure)
{
    if (secure.isEmpty() && nonSecure.isEmpty())
        return 255;
    if (!secure.isEmpty() && !nonSecure.isEmpty())
        return 5;
    return secure.isEmpty() ? 0 : 1;
}

/** 压一条内层包，并在尾部补 FF 到 4 KiB。没有输入时两条输出都是空。 */
bool compressSection(bool secc, const QByteArray &secure, const QByteArray &nonSecure, const FwmpTarget &target,
                     QByteArray *compressed, QByteArray *padded, QString *error)
{
    compressed->clear();
    padded->clear();
    if (secure.isEmpty() && nonSecure.isEmpty())
        return true;
    const QByteArray inner = fwmpBuildV1(secc, secure, nonSecure, target, error);
    if (inner.isEmpty())
        return false;
    *compressed = fwmpDeflateRaw(inner, error);
    if (compressed->isEmpty())
        return false;
    *padded = *compressed;
    padded->append(QByteArray(align4k(compressed->size()) - compressed->size(), char(0xff)));
    return true;
}

/** 从文件里切出一段压缩流。长度 0 时不取字节。填充必须全是 FF。 */
bool sliceSection(const QByteArray &file, int *cursor, quint32 length, QByteArray *compressed)
{
    const int aligned = align4k(int(length));
    if (*cursor < 64 || *cursor + aligned > file.size())
        return false;
    if (length == 0) {
        compressed->clear();
        return true;
    }
    *compressed = file.mid(*cursor, int(length));
    const QByteArray pad = file.mid(*cursor + int(length), aligned - int(length));
    for (int i = 0; i < pad.size(); ++i) {
        if (quint8(pad.at(i)) != 0xff)
            return false;
    }
    *cursor += aligned;
    return true;
}

} // namespace

QByteArray fwmpBuildV2(const FwmpV2Parts &parts, QString *detail, QString *error)
{
    const int seccType = sectionType(parts.seccSecure, parts.seccNonSecure);
    QByteArray comboSecure = parts.ccuSecure;
    QByteArray comboNonSecure = parts.ccuNonSecure;
    int ccuType = 255;
    if (!comboSecure.isEmpty() || !comboNonSecure.isEmpty()) {
        QString comboError;
        const QByteArray combo = fwmpBuildV1(false, comboSecure, comboNonSecure, parts.target, &comboError);
        if (combo.size() < 9) {
            if (error)
                *error = comboError;
            return QByteArray();
        }
        ccuType = quint8(combo.at(8));
    }
    if (seccType == 255 && ccuType == 255) {
        if (error)
            *error = QObject::tr("At least one image must be selected.");
        return QByteArray();
    }

    QByteArray seccCompressed;
    QByteArray seccPadded;
    QByteArray ccuSecureCompressed;
    QByteArray ccuSecurePadded;
    QByteArray ccuNonSecureCompressed;
    QByteArray ccuNonSecurePadded;
    if (!compressSection(true, parts.seccSecure, parts.seccNonSecure, parts.target, &seccCompressed, &seccPadded, error)
        || !compressSection(false, parts.ccuSecure, QByteArray(), parts.target, &ccuSecureCompressed, &ccuSecurePadded, error)
        || !compressSection(false, QByteArray(), parts.ccuNonSecure, parts.target, &ccuNonSecureCompressed, &ccuNonSecurePadded, error))
        return QByteArray();

    const int seccAligned = align4k(seccCompressed.size());
    const int ccuSecureAligned = align4k(ccuSecureCompressed.size());
    const int ccuNonSecureAligned = align4k(ccuNonSecureCompressed.size());
    if (seccAligned + ccuSecureAligned > kFrontLimit || ccuNonSecureAligned > kBackLimit) {
        if (error)
            *error = QObject::tr("Compressed size exceeds the device limit.");
        return QByteArray();
    }
    const int payloadLength = seccAligned + ccuSecureAligned + ccuNonSecureAligned;

    QByteArray file(64, 0);
    file.replace(0, 4, "FWMP");
    put8(file, 4, 2);
    put16(file, 5, 64);
    put8(file, 7, 0x0c);
    put8(file, 8, 1);
    put8(file, 9, 12);
    put8(file, 10, seccType);
    put8(file, 11, ccuType);
    put32(file, 12, quint32(seccCompressed.size()));
    put32(file, 16, quint32(ccuNonSecureCompressed.size()));
    put32(file, 20, quint32(payloadLength));
    put32(file, 56, quint32(ccuSecureCompressed.size()));
    file.append(seccPadded);
    file.append(ccuSecurePadded);
    file.append(ccuNonSecurePadded);
    if (file.size() != 64 + payloadLength) {
        if (error)
            *error = QObject::tr("FWMP does not follow the package rules.");
        return QByteArray();
    }
    const QByteArray hash = QCryptographicHash::hash(file.mid(64), QCryptographicHash::Sha256);
    file.replace(24, hash.size(), hash);
    put32(file, 60, 0);
    put32(file, 60, fwmpCrc32(file.left(64)));

    const QString checked = fwmpVerifyV2(file, nullptr);
    if (!checked.isEmpty()) {
        if (error)
            *error = checked;
        return QByteArray();
    }
    if (detail) {
        *detail = QObject::tr("FWMP V2 raw DEFLATE window 12 level 9.") + QLatin1Char('\n')
            + QObject::tr("SECC compressed %1 bytes, aligned %2.").arg(seccCompressed.size()).arg(seccAligned) + QLatin1Char('\n')
            + QObject::tr("CCU_S compressed %1 bytes, aligned %2.").arg(ccuSecureCompressed.size()).arg(ccuSecureAligned) + QLatin1Char('\n')
            + QObject::tr("CCU_NS compressed %1 bytes, aligned %2.").arg(ccuNonSecureCompressed.size()).arg(ccuNonSecureAligned) + QLatin1Char('\n')
            + QObject::tr("Front area %1 bytes, limit %2.").arg(seccAligned + ccuSecureAligned).arg(kFrontLimit) + QLatin1Char('\n')
            + QObject::tr("Back area %1 bytes, limit %2.").arg(ccuNonSecureAligned).arg(kBackLimit) + QLatin1Char('\n')
            + QObject::tr("File size %1 bytes.").arg(file.size()) + QLatin1Char('\n')
            + QObject::tr("Payload SHA256 %1").arg(QString::fromLatin1(hash.toHex()));
    }
    return file;
}

QString fwmpVerifyV2(const QByteArray &file, FwmpV2Parts *parts)
{
    if (file.size() < 64 || !file.startsWith("FWMP") || quint8(file.at(4)) != 2)
        return QObject::tr("FWMP does not follow the package rules.");
    quint16 headerSize = 0;
    quint32 seccLength = 0;
    quint32 ccuNonSecureLength = 0;
    quint32 payloadLength = 0;
    quint32 ccuSecureLength = 0;
    quint32 storedCrc = 0;
    if (!get16(file, 5, &headerSize) || headerSize != 64
        || quint8(file.at(7)) != 0x0c || quint8(file.at(8)) != 1 || quint8(file.at(9)) != 12
        || !get32(file, 12, &seccLength) || !get32(file, 16, &ccuNonSecureLength)
        || !get32(file, 20, &payloadLength) || !get32(file, 56, &ccuSecureLength)
        || !get32(file, 60, &storedCrc))
        return QObject::tr("FWMP does not follow the package rules.");
    QByteArray header = file.left(64);
    put32(header, 60, 0);
    if (fwmpCrc32(header) != storedCrc)
        return QObject::tr("FWMP does not follow the package rules.");
    const int seccAligned = align4k(int(seccLength));
    const int ccuSecureAligned = align4k(int(ccuSecureLength));
    const int ccuNonSecureAligned = align4k(int(ccuNonSecureLength));
    if (seccAligned + ccuSecureAligned > kFrontLimit || ccuNonSecureAligned > kBackLimit)
        return QObject::tr("Compressed size exceeds the device limit.");
    if (int(payloadLength) != seccAligned + ccuSecureAligned + ccuNonSecureAligned
        || file.size() != 64 + int(payloadLength))
        return QObject::tr("FWMP does not follow the package rules.");
    if (QCryptographicHash::hash(file.mid(64), QCryptographicHash::Sha256) != file.mid(24, 32))
        return QObject::tr("FWMP does not follow the package rules.");

    const int seccType = quint8(file.at(10));
    const int ccuType = quint8(file.at(11));
    const bool seccEmpty = seccLength == 0;
    const bool ccuSecureEmpty = ccuSecureLength == 0;
    const bool ccuNonSecureEmpty = ccuNonSecureLength == 0;
    if (seccEmpty && ccuSecureEmpty && ccuNonSecureEmpty)
        return QObject::tr("FWMP does not follow the package rules.");
    if ((seccType == 255) != seccEmpty || (seccType != 255 && seccType != 0 && seccType != 1 && seccType != 5))
        return QObject::tr("FWMP does not follow the package rules.");
    if (ccuType == 255 && (!ccuSecureEmpty || !ccuNonSecureEmpty))
        return QObject::tr("FWMP does not follow the package rules.");
    if (ccuType == 1 && (ccuSecureEmpty || !ccuNonSecureEmpty))
        return QObject::tr("FWMP does not follow the package rules.");
    if (ccuType == 0 && (!ccuSecureEmpty || ccuNonSecureEmpty))
        return QObject::tr("FWMP does not follow the package rules.");
    if (ccuType == 5 && (ccuSecureEmpty || ccuNonSecureEmpty))
        return QObject::tr("FWMP does not follow the package rules.");
    if (ccuType != 255 && ccuType != 0 && ccuType != 1 && ccuType != 5)
        return QObject::tr("FWMP does not follow the package rules.");

    int cursor = 64;
    QByteArray seccCompressed;
    QByteArray ccuSecureCompressed;
    QByteArray ccuNonSecureCompressed;
    if (!sliceSection(file, &cursor, seccLength, &seccCompressed)
        || !sliceSection(file, &cursor, ccuSecureLength, &ccuSecureCompressed)
        || !sliceSection(file, &cursor, ccuNonSecureLength, &ccuNonSecureCompressed)
        || cursor != file.size())
        return QObject::tr("FWMP does not follow the package rules.");

    FwmpV2Parts found;
    auto take = [&found](const QByteArray &compressed, int type, bool secc, QByteArray *secure, QByteArray *nonSecure) -> QString {
        if (compressed.isEmpty())
            return QString();
        int expected = 524352;
        if (type == 0)
            expected = 1048640;
        else if (type == 5)
            expected = 1572928;
        else if (type != 1)
            return QObject::tr("FWMP does not follow the package rules.");
        QByteArray plain;
        const QString inflated = fwmpInflateRaw(compressed, expected, &plain);
        if (!inflated.isEmpty())
            return inflated;
        FwmpV1Parts inner;
        const QString verified = fwmpVerifyV1(plain, &inner);
        if (!verified.isEmpty())
            return verified;
        if (inner.secc != secc || inner.type != quint8(type))
            return QObject::tr("FWMP does not follow the package rules.");
        *secure = inner.secure;
        *nonSecure = inner.nonSecure;
        found.target = inner.target;
        return QString();
    };
    const QString seccError = take(seccCompressed, seccType, true, &found.seccSecure, &found.seccNonSecure);
    if (!seccError.isEmpty())
        return seccError;
    QByteArray ignored;
    const QString secureError = take(ccuSecureCompressed, 1, false, &found.ccuSecure, &ignored);
    if (!secureError.isEmpty())
        return secureError;
    const QString nonSecureError = take(ccuNonSecureCompressed, 0, false, &ignored, &found.ccuNonSecure);
    if (!nonSecureError.isEmpty())
        return nonSecureError;
    if (parts)
        *parts = found;
    return QString();
}
