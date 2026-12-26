#include "FwmpSign.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>

namespace {

const quint32 kMagic = 0x96f3b83d;
const quint16 kTlvInfo = 0x6907;
const quint16 kTlvProt = 0x6908;
const quint16 kKeyHash = 0x01;
const quint16 kPubKey = 0x02;

const FwmpProduct kProducts[] = {
    {"G0", true, "h573", "DEV-CCU", "G0-V2G"},
    {"RAT", true, "h573", "DEV-CCU", "RAT-V2G"},
    {"RD0047", true, "h573", "DEV-CCU", "RD0047-V2G"},
    {"RD0050", true, "h573", "DEV-CCU", "RD0047-V2G"},
    {"EAW", true, "h573", "DEV-CCU", "A0-V2G"},
    {"SECC", false, "h5f4", "DEV-SECC", "SECC-AC-1"},
    {"RD0047-GD", false, "h737", "DEV-CCU", "RD0047-GD"},
};

/** 从偏移读一个小端 16 位整数。越界返回 false。 */
bool readU16(const QByteArray &bytes, int offset, quint16 *out)
{
    if (!out || offset < 0 || offset + 1 >= bytes.size())
        return false;
    *out = quint16(quint8(bytes.at(offset))) | (quint16(quint8(bytes.at(offset + 1))) << 8);
    return true;
}

/** 从偏移读一个小端 32 位整数。越界返回 false。 */
bool readU32(const QByteArray &bytes, int offset, quint32 *out)
{
    quint16 lo = 0;
    quint16 hi = 0;
    if (!readU16(bytes, offset, &lo) || !readU16(bytes, offset + 2, &hi))
        return false;
    *out = quint32(lo) | (quint32(hi) << 16);
    return true;
}

/** 走过一块 TLV。expectedTotal 非 0 时，块长度必须等于它。至少要有一个签名类型则 wantSignature 为真。 */
bool walkTlv(const QByteArray &bytes, int offset, quint16 magic, int expectedTotal, bool wantSignature, int *next)
{
    quint16 gotMagic = 0;
    quint16 total = 0;
    if (!readU16(bytes, offset, &gotMagic) || gotMagic != magic)
        return false;
    if (!readU16(bytes, offset + 2, &total) || total < 4)
        return false;
    if (expectedTotal != 0 && int(total) != expectedTotal)
        return false;
    if (quint64(offset) + total > quint64(bytes.size()))
        return false;
    const int end = offset + int(total);
    int cursor = offset + 4;
    bool signature = false;
    while (cursor < end) {
        quint16 type = 0;
        quint16 length = 0;
        if (!readU16(bytes, cursor, &type) || !readU16(bytes, cursor + 2, &length))
            return false;
        cursor += 4;
        if (cursor + int(length) > end)
            return false;
        if (type >= 0x20 && type <= 0x24)
            signature = true;
        cursor += int(length);
    }
    if (wantSignature && !signature)
        return false;
    if (next)
        *next = end;
    return true;
}

/** 程序所在目录。 */
QString appDir()
{
    return QDir(QCoreApplication::applicationDirPath()).absolutePath();
}

/** 源码旁的 ACSF 父目录。运行目录里已经有 ACSF 时用运行目录。 */
QString acsfParent()
{
    const QString inside = QStringLiteral("G0/G0-test/windows-tfm-tools/flash_stm32h573.bat");
    const QString marker = QStringLiteral("ACSF/") + inside;
    if (QFileInfo::exists(QDir(appDir()).absoluteFilePath(marker)))
        return appDir();
#ifdef ACSF_DIR
    const QString compiled = QDir::cleanPath(QString::fromUtf8(ACSF_DIR));
    if (QFileInfo::exists(QDir(compiled).filePath(inside)))
        return QFileInfo(compiled).dir().absolutePath();
#endif
    return QString();
}

/** root 下面有 sign_kit/sign.bat 时返回这个 kit 目录。 */
QString kitUnder(const QString &root)
{
    if (root.isEmpty())
        return QString();
    const QString bat = QDir(root).filePath(QStringLiteral("sign_kit/sign.bat"));
    return QFileInfo::exists(bat) ? QFileInfo(bat).absolutePath() : QString();
}

} // namespace

int fwmpProductCount()
{
    return int(sizeof(kProducts) / sizeof(kProducts[0]));
}

const FwmpProduct &fwmpProductAt(int index)
{
    if (index < 0 || index >= fwmpProductCount())
        return kProducts[0];
    return kProducts[index];
}

QString fwmpSignKit()
{
    const QString beside = kitUnder(appDir());
    if (!beside.isEmpty())
        return beside;
    const QString packaged = kitUnder(acsfParent());
    if (!packaged.isEmpty())
        return packaged;
    const QString fallback = QStringLiteral("C:/Users/13584/Desktop/stm32h5xx/tool/qt_tool/sign_kit/sign.bat");
    return QFileInfo::exists(fallback) ? QFileInfo(fallback).absolutePath() : QString();
}

QString fwmpSignConfig(const QString &filePath, const QString &key)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        if (line.left(eq).trimmed().compare(key, Qt::CaseInsensitive) != 0)
            continue;
        QString value = line.mid(eq + 1).trimmed();
        const int hash = value.indexOf(QLatin1Char('#'));
        if (hash >= 0)
            value = value.left(hash).trimmed();
        return value;
    }
    return QString();
}

bool fwmpSignVersionOk(const QString &version)
{
    return QRegularExpression(QStringLiteral("^\\d+\\.\\d+\\.\\d+(?:\\+\\d+)?$")).match(version).hasMatch();
}

QString fwmpKeyPem(const QString &kit, const QString &profile, bool secure)
{
    // RD0047-GD 远程签名只有一把公钥，文件名不带 SPE 或 NS。
    if (profile == QLatin1String("RD0047-GD"))
        return QDir(kit).filePath(QStringLiteral("keys/RD0047-GD.pem"));
    const QString id = profile + QLatin1Char('-') + (secure ? QStringLiteral("SPE") : QStringLiteral("NS"));
    return QDir(kit).filePath(QStringLiteral("keys/") + id + QStringLiteral(".pem"));
}

bool fwmpPemHash(const QString &pemPath, QByteArray *hash, QString *error)
{
    QFile file(pemPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QObject::tr("Cannot find public key: %1").arg(QDir::toNativeSeparators(pemPath));
        return false;
    }
    QString text = QString::fromLatin1(file.readAll());
    file.close();
    text.replace(QStringLiteral("-----BEGIN PUBLIC KEY-----"), QString());
    text.replace(QStringLiteral("-----END PUBLIC KEY-----"), QString());
    text.remove(QRegularExpression(QStringLiteral("\\s")));
    const QByteArray der = QByteArray::fromBase64(text.toLatin1());
    if (der.isEmpty()) {
        if (error)
            *error = QObject::tr("Cannot find public key: %1").arg(QDir::toNativeSeparators(pemPath));
        return false;
    }
    if (hash)
        *hash = QCryptographicHash::hash(der, QCryptographicHash::Sha256);
    return true;
}

QByteArray fwmpImageKeyHash(const QByteArray &image)
{
    quint32 magic = 0;
    quint16 headerSize = 0;
    quint16 protectedSize = 0;
    quint32 imageSize = 0;
    if (!readU32(image, 0, &magic) || magic != kMagic)
        return QByteArray();
    if (!readU16(image, 8, &headerSize) || !readU16(image, 10, &protectedSize) || !readU32(image, 12, &imageSize))
        return QByteArray();
    if (headerSize < 32 || quint64(headerSize) + imageSize > quint64(image.size()))
        return QByteArray();
    int offset = int(headerSize) + int(imageSize);
    if (protectedSize > 0) {
        int next = offset;
        if (!walkTlv(image, offset, kTlvProt, protectedSize, false, &next))
            return QByteArray();
        offset = next;
    }
    quint16 areaMagic = 0;
    quint16 total = 0;
    if (!readU16(image, offset, &areaMagic) || areaMagic != kTlvInfo || !readU16(image, offset + 2, &total))
        return QByteArray();
    if (quint64(offset) + total > quint64(image.size()))
        return QByteArray();
    const int end = offset + int(total);
    int cursor = offset + 4;
    QByteArray keyHash;
    QByteArray publicKey;
    while (cursor + 4 <= end) {
        quint16 type = 0;
        quint16 length = 0;
        if (!readU16(image, cursor, &type) || !readU16(image, cursor + 2, &length))
            return QByteArray();
        cursor += 4;
        if (cursor + int(length) > end)
            return QByteArray();
        if (type == kKeyHash)
            keyHash = image.mid(cursor, length);
        else if (type == kPubKey)
            publicKey = image.mid(cursor, length);
        cursor += int(length);
    }
    if (!keyHash.isEmpty())
        return keyHash;
    if (!publicKey.isEmpty())
        return QCryptographicHash::hash(publicKey, QCryptographicHash::Sha256);
    return QByteArray();
}

FwmpSignMode fwmpImageSignMode(const QByteArray &imageHash, const QByteArray &devHash, const QByteArray &remoteHash)
{
    if (!imageHash.isEmpty() && imageHash == devHash)
        return FwmpSignMode::Development;
    if (!imageHash.isEmpty() && imageHash == remoteHash)
        return FwmpSignMode::Remote;
    return FwmpSignMode::Unknown;
}

FwmpImageCheck fwmpCheckImage(const QByteArray &bytes, int expectedSize)
{
    FwmpImageCheck result;
    quint32 magic = 0;
    if (!readU32(bytes, 0, &magic) || magic != kMagic) {
        result.kind = FwmpImageKind::Unsigned;
        return result;
    }
    quint16 headerSize = 0;
    quint16 protectedSize = 0;
    quint32 imageSize = 0;
    if (!readU16(bytes, 8, &headerSize) || headerSize < 32 || headerSize > 4096
        || !readU16(bytes, 10, &protectedSize)
        || !readU32(bytes, 12, &imageSize) || imageSize == 0
        || quint64(headerSize) + imageSize > quint64(bytes.size())) {
        result.kind = FwmpImageKind::Invalid;
        result.error = QObject::tr("Not a signed image.");
        return result;
    }
    int offset = int(headerSize) + int(imageSize);
    if (protectedSize > 0) {
        int next = offset;
        if (!walkTlv(bytes, offset, kTlvProt, protectedSize, false, &next)) {
            result.kind = FwmpImageKind::Invalid;
            result.error = QObject::tr("Not a signed image.");
            return result;
        }
        offset = next;
    }
    if (!walkTlv(bytes, offset, kTlvInfo, 0, true, nullptr)) {
        result.kind = FwmpImageKind::Invalid;
        result.error = QObject::tr("Not a signed image.");
        return result;
    }
    if (bytes.size() != expectedSize) {
        result.kind = FwmpImageKind::Invalid;
        result.error = QObject::tr("Signed image length is %1 bytes, expected %2.").arg(bytes.size()).arg(expectedSize);
        return result;
    }
    result.kind = FwmpImageKind::Signed;
    return result;
}

FwmpSigner::FwmpSigner(QObject *parent)
    : QObject(parent)
{
}

bool FwmpSigner::running() const
{
    return m_running;
}

void FwmpSigner::start(const FwmpSignRequest &request)
{
    if (m_running)
        return;
    m_kit = fwmpSignKit();
    if (m_kit.isEmpty()) {
        finish(false, QObject::tr("Cannot find sign kit: %1").arg(QStringLiteral("sign_kit")));
        return;
    }
    if (!request.version.isEmpty() && !fwmpSignVersionOk(request.version)) {
        finish(false, QObject::tr("Version must look like 2.3.1."));
        return;
    }
    const QString bat = QDir(m_kit).filePath(QStringLiteral("sign.bat"));
    const QFileInfo input(request.inputPath);
    m_expected = QDir::toNativeSeparators(input.dir().filePath(input.completeBaseName() + QStringLiteral("_signed.bin")));
    QStringList args;
    args << QStringLiteral("/c")
         << QDir::toNativeSeparators(bat)
         << QStringLiteral("--chip")
         << request.chip
         << (request.remote ? QStringLiteral("--prod") : QStringLiteral("--dev"))
         << QStringLiteral("--profile")
         << request.profile;
    if (!request.version.isEmpty())
        args << QStringLiteral("--version") << request.version;
    args << (request.secure ? QStringLiteral("s") : QStringLiteral("ns"))
         << QDir::toNativeSeparators(request.inputPath);

    QStringList shown;
    for (int i = 1; i < args.size(); ++i) {
        const QString arg = args.at(i);
        if (arg.contains(QLatin1Char(' ')) || arg.contains(QLatin1Char('\t')))
            shown << QLatin1Char('"') + arg + QLatin1Char('"');
        else
            shown << arg;
    }
    emit logReady(QObject::tr("Sign kit: %1").arg(QDir::toNativeSeparators(m_kit)) + QLatin1Char('\n'));
    emit logReady(QObject::tr("Signing %1 %2").arg(request.secure ? QStringLiteral("S") : QStringLiteral("NS"),
                                                    QDir::toNativeSeparators(request.inputPath))
                  + QLatin1Char('\n'));
    emit logReady(shown.join(QLatin1Char(' ')) + QLatin1Char('\n'));

    m_process = new QProcess(this);
    m_process->setWorkingDirectory(m_kit);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, [this]() {
        if (!m_process)
            return;
        const QString text = QString::fromLocal8Bit(m_process->readAllStandardOutput());
        if (!text.isEmpty())
            emit logReady(text);
    });
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int code, QProcess::ExitStatus status) {
                if (!m_process || !m_running)
                    return;
                const QString tail = QString::fromLocal8Bit(m_process->readAllStandardOutput());
                if (!tail.isEmpty())
                    emit logReady(tail);
                QProcess *process = m_process;
                m_process = nullptr;
                process->deleteLater();
                const bool ok = status != QProcess::CrashExit && code == 0 && QFileInfo::exists(m_expected);
                if (!ok && !QFileInfo::exists(m_expected))
                    finish(false, code == 0 ? QObject::tr("Cannot find file: %1").arg(m_expected)
                                            : QObject::tr("Signing failed, exit code %1").arg(code));
                else if (!ok)
                    finish(false, QObject::tr("Signing failed, exit code %1").arg(code));
                else
                    finish(true, QString());
            });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_process)
            return;
        QProcess *process = m_process;
        m_process = nullptr;
        process->disconnect(this);
        process->deleteLater();
        finish(false, QObject::tr("Cannot start script: %1").arg(QDir(m_kit).filePath(QStringLiteral("sign.bat"))));
    });
    m_running = true;
    m_process->start(QStringLiteral("cmd.exe"), args);
}

void FwmpSigner::finish(bool ok, const QString &message)
{
    m_running = false;
    emit finished(ok, message, m_expected);
}
