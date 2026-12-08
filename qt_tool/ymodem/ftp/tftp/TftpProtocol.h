#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QString>
#include <QVector>

namespace TftpQt {

constexpr quint16 DefaultPort = 69;          // TFTP 默认端口
constexpr int DefaultBlockSize = 512;        // 未协商时的块大小，字节
constexpr int MinBlockSize = 8;
constexpr int MaxBlockSize = 65464;
constexpr int EthernetBlockSize = 1468;

enum class Opcode : quint16 {
    Rrq = 1,
    Wrq = 2,
    Data = 3,
    Ack = 4,
    Error = 5,
    Oack = 6
};

enum class ErrorCode : quint16 {
    NotDefined = 0,
    FileNotFound = 1,
    AccessViolation = 2,
    DiskFull = 3,
    IllegalOperation = 4,
    UnknownTransferId = 5,
    FileExists = 6,
    NoSuchUser = 7,
    OptionRefused = 8
};

struct Option {  // RFC 2347 选项，名字和值都是字节串
    QByteArray name;
    QByteArray value;
};

struct Packet {  // 解析后的一帧
    Opcode opcode = Opcode::Error;  // 操作码
    QByteArray filename;            // 读/写请求里的文件名
    QByteArray mode;                // netascii 或 octet
    QVector<Option> options;        // 请求或 OACK 里的选项
    quint16 block = 0;              // 数据或确认的块号
    QByteArray data;                // 数据块内容
    quint16 errorCode = 0;          // 错误码
    QByteArray errorMessage;        // 错误文字
    bool valid = false;             // 解析是否成功
};

Packet decodePacket(const QByteArray &raw);  // 解析一帧。失败时 valid 为假
QByteArray encodeRequest(Opcode opcode, const QByteArray &filename, const QByteArray &mode,
                         const QVector<Option> &options);  // 读请求或写请求
QByteArray encodeData(quint16 block, const QByteArray &data);  // 数据包，block 从 1 起
QByteArray encodeAck(quint16 block);                            // 确认块号
QByteArray encodeError(quint16 code, const QByteArray &message);  // 错误包
QByteArray encodeOack(const QVector<Option> &options);          // 选项确认

bool optionNameIs(const QByteArray &name, const char *expected);  // 选项名忽略大小写
QByteArray optionValue(const QVector<Option> &options, const char *name);  // 没有则空

QString opcodeName(Opcode opcode);          // 给人看的操作码名字
QString errorCodeName(quint16 code);        // 给人看的错误码名字
bool samePeer(const QHostAddress &left, const QHostAddress &right);  // 同一对端地址

QString safeChildPath(const QString &root, const QByteArray &relativeName, QString *errorMessage);  // 限制在根目录内的子路径

} // namespace TftpQt
