#ifndef FWMPSIGN_H
#define FWMPSIGN_H

#include <QByteArray>
#include <QObject>
#include <QString>

class QProcess;

/** 签名工具里的一个产品。chip 是传给 sign.bat 的 --chip。h573 为真表示压缩窗口里的 EVCC 产品。 */
struct FwmpProduct
{
    const char *name;
    bool h573;
    const char *chip;
    const char *devProfile;
    const char *prodProfile;
};

/** 交给 sign.bat 的一次签名。version 为空时用配置文件里的版本。 */
struct FwmpSignRequest
{
    QString chip;
    QString profile;
    bool remote = false;
    bool secure = true;
    QString version;
    QString inputPath;
};

/** 已签名镜像相对开发公钥和远程公钥的归类。 */
enum class FwmpSignMode
{
    Unknown,
    Development,
    Remote
};

/** 一个文件在签名模块看来的状态。 */
enum class FwmpImageKind
{
    Unreadable,
    Unsigned,
    Signed,
    Invalid
};

/** 签名结构检查的结果。error 在 Invalid 时有原因。 */
struct FwmpImageCheck
{
    FwmpImageKind kind = FwmpImageKind::Unreadable;
    QString error;
};

int fwmpProductCount();                                  // 产品和「签名打包」用的是同一张表
const FwmpProduct &fwmpProductAt(int index);             // 下标超出范围时回到第 0 项
QString fwmpSignKit();                                   // sign.bat 所在目录，找不到返回空
QString fwmpSignConfig(const QString &filePath, const QString &key);  // 读 config.h573、config.h5f4 或 config.h737 的一行
bool fwmpSignVersionOk(const QString &version);          // 空字符串不算合法版本
QString fwmpKeyPem(const QString &kit, const QString &profile, bool secure);  // 该档该侧的公钥 pem。RD0047-GD 用 keys/RD0047-GD.pem
bool fwmpPemHash(const QString &pemPath, QByteArray *hash, QString *error);   // SPKI DER 的 SHA256
QByteArray fwmpImageKeyHash(const QByteArray &image);    // TLV KEYHASH，没有则对公钥 TLV 做 SHA256
FwmpSignMode fwmpImageSignMode(const QByteArray &imageHash, const QByteArray &devHash, const QByteArray &remoteHash);  // 对上哪一把公钥
FwmpImageCheck fwmpCheckImage(const QByteArray &bytes, int expectedSize);  // 有 MCUboot 魔数才查结构和槽位长度

/**
 * 跑一次 sign.bat。输出路径由脚本决定，是输入文件旁边的 _signed.bin。
 * 调用方负责把签好的文件挪到最终位置。
 */
class FwmpSigner : public QObject
{
    Q_OBJECT

public:
    explicit FwmpSigner(QObject *parent = nullptr);  // 还没启动脚本
    bool running() const;                            // 脚本还在跑
    void start(const FwmpSignRequest &request);      // 启动 cmd /c sign.bat

signals:
    void logReady(const QString &text);  // 脚本刚打出的一段文字
    void finished(bool ok, const QString &message, const QString &signedPath);  // 结束。失败时 signedPath 仍是预期输出，方便删掉半成品

private:
    void finish(bool ok, const QString &message);  // 停掉进程并发出 finished

    QProcess *m_process = nullptr;
    QString m_expected;
    QString m_kit;
    bool m_running = false;
};

#endif
