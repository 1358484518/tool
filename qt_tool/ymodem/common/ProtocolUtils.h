#ifndef PROTOCOLUTILS_H
#define PROTOCOLUTILS_H

#include <QByteArray>
#include <QDateTime>
#include <QString>

/** HEX 编解码、CRC16 Modbus、时间戳。串口和网络发送前都会用到。 */
namespace ProtocolUtils {

/** 从文本里抽出 0-9A-Fa-f。末尾单独一位时在它前面补 0，例如 01 2 变成 01 02。 */
inline QByteArray hexStringToBytes(const QString &str)
{
    const QByteArray latin = str.toLatin1();
    QByteArray hex;
    hex.reserve(latin.size() + 1);
    for (char c : latin) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))
            hex.append(c);
    }
    // 最后一位是单独的半字节，高位补 0，不改前面已经成对的字节。
    if (hex.size() % 2 != 0)
        hex.insert(hex.size() - 1, '0');
    return QByteArray::fromHex(hex);
}

/** 字节转空格分隔的大写 HEX，例如 "01 0A FF"。 */
inline QString bytesToHexString(const QByteArray &data)
{
    return QString::fromLatin1(data.toHex(' ')).toUpper();
}

/** Modbus CRC16，低字节在前。 */
inline quint16 crc16Modbus(const QByteArray &data)
{
    quint16 crc = 0xFFFF;
    for (unsigned char byte : data) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x0001)
                crc = (crc >> 1) ^ 0xA001;
            else
                crc >>= 1;
        }
    }
    return crc;
}

/** 在数据末尾追加 Modbus CRC16（低字节在前）。空数据原样返回。 */
inline QByteArray appendCrc16Modbus(QByteArray data)
{
    if (data.isEmpty())
        return data;
    const quint16 crc = crc16Modbus(data);
    data.append(static_cast<char>(crc & 0xFF));
    data.append(static_cast<char>((crc >> 8) & 0xFF));
    return data;
}

/** 按发送设置把文本编成字节。hex 时不走行尾。lineEnding：0 无，1 CR，2 LF，3 CRLF。local8Bit 为真用系统编码，否则 UTF-8。勾了 CRC 就在末尾加 Modbus CRC16。 */
inline QByteArray encodeSendPayload(const QString &text, bool hex, int lineEnding, bool addCrc, bool local8Bit)
{
    QByteArray data;
    if (hex) {
        data = hexStringToBytes(text);
    } else {
        data = local8Bit ? text.toLocal8Bit() : text.toUtf8();
        // 行尾只加在文本后面。0 不加，1 CR，2 LF，3 CRLF。
        switch (lineEnding) {
        case 1: data.append('\r'); break;
        case 2: data.append('\n'); break;
        case 3: data.append("\r\n"); break;
        default: break;
        }
    }
    if (addCrc)
        data = appendCrc16Modbus(data);
    return data;
}

/** 当前时间，格式 HH:mm:ss.zzz，给接收区当时间戳。 */
inline QString timestampMs()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
}

/** 自动保存一条接收。文件里已有内容时先换行，再写时间戳和原始字节。串口和网络共用。 */
inline QByteArray rxAutoSaveChunk(qint64 fileSize, const QByteArray &data)
{
    QString stamp = QStringLiteral("[%1] ").arg(timestampMs());
    if (fileSize > 0)
        stamp.prepend(QLatin1Char('\n'));
    return stamp.toUtf8() + data;
}

} // namespace ProtocolUtils

#endif // PROTOCOLUTILS_H
