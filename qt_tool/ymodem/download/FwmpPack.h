#ifndef FWMPPACK_H
#define FWMPPACK_H

#include <QByteArray>
#include <QDialog>
#include <QString>

struct FwmpPayload {
    QByteArray bytes;
    quint8 imageType = 0;  // 0 是 NS，1 是 S
};

bool readFwmpPayload(const QString &path, FwmpPayload *payload, QString *error);  // 核对魔数、头、长度和 SHA-256

class QComboBox;
class QEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class FwmpSigner;

class QListWidget;
class QTableWidget;

// 只读对比多个固件：FWMP 打包头，以及内存里的 MCUboot 签名信息。不写回原文件。
class PackageInspectDialog : public QDialog
{
    Q_OBJECT

public:
    explicit PackageInspectDialog(QWidget *parent = nullptr);  // 打开只读对比窗口

protected:
    void changeEvent(QEvent *event) override;  // 语言切换时刷新文字

private:
    void retranslateUi();  // 按当前语言重写窗口文字
    void addFiles();     // 多选加入列表，不立刻解析
    void removeFiles();  // 从列表去掉选中的文件
    void compare();      // 重新只读打开列表里的文件，刷新对比
    void loadPaths();    // 打开时填回上次的文件列表
    void savePaths() const;  // 记住文件列表

    QListWidget *m_files = nullptr;  // 待对比的固件路径
    QPushButton *m_add = nullptr;
    QPushButton *m_remove = nullptr;
    QPushButton *m_compare = nullptr;
    QTableWidget *m_table = nullptr;  // 对比结果
    QLabel *m_note = nullptr;         // 只读说明
};

class QTableWidget;

// 选择一份已打包或已签名的固件，显示打包和签名信息，并可写出解包或去掉签名的 bin。不改原文件。
class FirmwareRestoreDialog : public QDialog
{
    Q_OBJECT

public:
    explicit FirmwareRestoreDialog(QWidget *parent = nullptr);  // 打开固件还原窗口

protected:
    void changeEvent(QEvent *event) override;  // 语言切换时刷新文字

private:
    void retranslateUi();  // 按当前语言重写窗口文字
    void chooseFile();     // 选择 bin、fwmp 或 hex，选中后刷新信息
    void refresh();        // 只读打开当前文件，填打包和签名信息
    void writeUnpacked();  // 有 FWMP 时去掉包头，写到窗口里的路径
    void writeUnsigned();  // 去掉 MCUboot 头和签名。打包的先写出解包文件
    void writeCompressed();  // 还原 V2 压缩包：每个槽位一份 V1，SECC 两侧都在时再写合包
    void fillOutputPaths();  // 按当前固件填默认输出路径
    void loadPaths();        // 打开时填回上次的固件和输出路径
    void savePaths() const;  // 记住固件和输出路径
    void browseUnpacked();   // 选择解包输出路径
    void browseUnsigned();   // 选择去签名输出路径
    QString askSavePath(const QString &suggested);  // 选择写出路径。取消返回空

    QPushButton *m_choose = nullptr;
    QLabel *m_path = nullptr;          // 当前固件路径
    QTableWidget *m_table = nullptr;   // 打包和签名信息
    QLabel *m_unpackedOutLabel = nullptr;
    QLineEdit *m_unpackedOut = nullptr;
    QPushButton *m_unpackedBrowse = nullptr;
    QLabel *m_unsignedOutLabel = nullptr;
    QLineEdit *m_unsignedOut = nullptr;
    QPushButton *m_unsignedBrowse = nullptr;
    QPushButton *m_unpacked = nullptr;
    QPushButton *m_unsigned = nullptr;
    QPushButton *m_compressed = nullptr;  // 还原 V2 压缩固件
    QLabel *m_status = nullptr;  // 写出结果
    QString m_file;              // 当前选中的固件路径
};

// 给未签名镜像签名，或给已签名镜像加上 FWMP。和固件还原相反。不改原文件。
class SignPackDialog : public QDialog
{
    Q_OBJECT

public:
    explicit SignPackDialog(QWidget *parent = nullptr);  // 打开签名打包窗口
    void setDownloadBusy(bool busy);  // 下载进行中时停住两个输出按钮

signals:
    void signingChanged(bool running);  // 签名开始或结束。下载页据此停住烧录

protected:
    void changeEvent(QEvent *event) override;  // 语言切换时刷新文字

private:
    void retranslateUi();       // 按当前语言重写窗口文字
    void updateProfileText();   // 按产品和开发/远程显示将使用的签名配置
    void loadStoredVersions();  // 从当前产品的 config 读出当前版本，不写回
    void applySideForProduct(); // RD0047-GD 只有 NS，其它产品可以选 S 或 NS
    void updateButtons();       // 按是否正在签名，启用或停住输出按钮
    void chooseFile();          // 选择待签名或待打包的固件
    void fillOutputPaths();     // 按当前固件填默认输出路径
    void loadPaths();           // 打开时填回上次的固件和输出路径
    void savePaths() const;     // 记住固件和输出路径
    void browseSigned();        // 选择签名输出路径
    void browsePackage();       // 选择打包输出路径
    void refresh();             // 只读打开当前文件，填打包和签名信息
    void outputSigned();        // 未签名则签名；已有 MCUboot 魔数则不写
    void outputPacked();        // 已签名只打包；未签名先签名再打包；合法 FWMP 不写
    void begin(bool packAfter);  // packAfter 为真时签名结束后继续打包
    void startSign(const QByteArray &bytes, bool fileIsBin, bool packAfter);  // 把镜像交给签名模块
    void finishSign(bool ok, const QString &message);  // 签名结束，成功时按需要继续打包
    void onSignerFinished(bool ok, const QString &message, const QString &signedPath);  // 签名模块结束，再按需要打旧格式的包
    QString askSavePath(const QString &suggested, const QString &filter, const QString &suffix);  // 选择写出路径。取消返回空
    bool writePackedFile(const QByteArray &signedBytes, const QString &out, QString *message);  // 写到选好的路径
    void showResult(bool ok, const QString &message);  // 在状态行显示成功或失败
    void appendLog(const QString &text);               // 往窗口日志追加一行
    void dropTemp();                                   // 删掉签名用的临时文件

    QComboBox *m_product = nullptr;       // 产品，决定芯片和签名配置
    QLabel *m_profile = nullptr;          // 当前将使用的签名配置名
    QLabel *m_versionSLabel = nullptr;
    QLineEdit *m_versionS = nullptr;      // S 槽版本，可空
    QLabel *m_versionNLabel = nullptr;
    QLineEdit *m_versionN = nullptr;      // NS 槽版本，可空
    QRadioButton *m_sideS = nullptr;      // 签 S 镜像
    QRadioButton *m_sideN = nullptr;      // 签 NS 镜像
    QRadioButton *m_dev = nullptr;        // 开发签名
    QRadioButton *m_remote = nullptr;     // 远程签名
    QPushButton *m_choose = nullptr;
    QLabel *m_path = nullptr;
    QLabel *m_signedOutLabel = nullptr;
    QLineEdit *m_signedOut = nullptr;
    QPushButton *m_signedBrowse = nullptr;
    QLabel *m_fwmpOutLabel = nullptr;
    QLineEdit *m_fwmpEdit = nullptr;
    QPushButton *m_fwmpBrowse = nullptr;
    QTableWidget *m_table = nullptr;
    QPushButton *m_signed = nullptr;      // 只输出签名文件
    QPushButton *m_packed = nullptr;      // 输出旧格式 FWMP
    QPlainTextEdit *m_log = nullptr;      // 签名程序的输出
    QLabel *m_status = nullptr;           // 成功或失败
    FwmpSigner *m_signer = nullptr;       // 调用 sign.bat 的签名模块
    QString m_file;                       // 当前选中的固件
    QString m_kit;                        // sign_kit 目录
    QString m_chip;                       // h573、h5f4 或 h737
    QString m_profileName;                // 传给 sign.bat 的 profile
    QString m_signInput;                  // 交给签名模块的输入路径
    QString m_expectedSigned;             // 签名模块应写出的 _signed.bin
    QString m_finalSigned;                // 用户选择的签名输出路径
    QString m_fwmpOut;                    // 用户选择的打包输出路径
    QString m_tempInput;                  // 签名前拷出的临时输入
    quint8 m_imageType = 1;               // 旧包头类型：0 NS，1 S
    bool m_production = false;            // 真为远程签名，假为开发签名
    bool m_packAfter = false;             // 签名成功后是否继续打包
    bool m_downloadBusy = false;          // 下载进行中，输出按钮停住
    bool m_signing = false;               // 签名进程还在跑
};

#endif // FWMPPACK_H
