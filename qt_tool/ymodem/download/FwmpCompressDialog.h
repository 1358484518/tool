#ifndef FWMPCOMPRESSDIALOG_H
#define FWMPCOMPRESSDIALOG_H

#include <QByteArray>
#include <QDialog>
#include <QString>
#include <QVector>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTemporaryDir;
class FwmpSigner;

/**
 * 签名打包压缩。四个槽位可单独出签名 BIN、FWMP V1，或按说明文档出 FWMP V2。
 * 没签名的先走 sign.bat。已经是包的必须符合说明文档。签名必须同为开发或同为远程。
 */
class FwmpCompressDialog : public QDialog
{
    Q_OBJECT

public:
    explicit FwmpCompressDialog(QWidget *parent = nullptr);  // 建窗口并填回上次路径
    ~FwmpCompressDialog() override;                           // 关掉时记下输入路径和输出目录
    void setDownloadBusy(bool busy);                          // 下载进行中时停住检查和三个输出

signals:
    void signingChanged(bool running);  // 真正调用 sign.bat 时通知下载页停住烧录

protected:
    void changeEvent(QEvent *event) override;       // 语言切换时重写本窗口文字
    void closeEvent(QCloseEvent *event) override;   // 关闭窗口前保存路径

private:
    enum class Job { Check, SignedFiles, PackV1, PackV2 };  // 这次按钮要做的事
    enum class SignMode { None, Development, Remote };      // 由公钥哈希判断出来的签名种类

    /** 一个输入槽。secc 为真是 SECC，secure 为真是 S。 */
    struct Slot
    {
        const char *name = nullptr;
        bool secc = false;
        bool secure = false;
        int size = 0;
        QCheckBox *check = nullptr;
        QLineEdit *path = nullptr;
        QPushButton *browse = nullptr;
        QByteArray bin;          // 已签名、长度刚好的 BIN
        QByteArray toSign;       // 还没签名、准备交给 sign.bat 的内容
        bool needsSign = false;
        SignMode mode = SignMode::None;
    };

    void retranslateUi();                 // 按当前语言重写本窗口文字
    void loadVersions();                  // 从当前产品的 config 读 S、NS 版本
    void loadSettings();                  // 打开时填回上次的路径和目标信息
    void saveSettings() const;            // 把路径和目标信息写入 QSettings
    void updateButtons();                 // 忙或下载中时停住按钮
    void browseSlot();                    // 给发出信号的那一行选文件
    void chooseDirectory();               // 选择输出目录
    void runCheck();                      // 只检查，不签名也不写文件
    void runSigned();                     // 输出签名 BIN
    void runV1();                         // 输出 FWMP V1
    void runV2();                         // 输出 FWMP V2 和同名 txt
    void start(Job job);                  // 先分类，缺签名就排队签，否则直接产出
    void signNext();                      // 签队列里的下一个未签名文件
    void onSignFinished(bool ok, const QString &message, const QString &signedPath);  // sign.bat 结束
    void finishSignQueue();               // 签名都完成后做签名一致性检查并产出
    void produce();                       // 按 m_job 写文件
    void endJob();                        // 清掉临时目录并放开按钮
    void fail(const QString &message);    // 记日志、弹警告，然后结束这次操作
    void succeed(const QString &message); // 记日志并提示成功
    void log(const QString &text);        // 往窗口日志追加一行
    bool gather(QString *error);          // 读勾选的文件，分成已签名或待签名
    bool modesAgree(QString *error) const;  // 已签名的必须同为开发或同为远程
    QString modeName(SignMode mode) const;  // 签名种类的英文源文
    bool classifySlot(Slot *slot, QString *error);  // 判断这一槽是包、已签名还是待签名
    bool matchKey(Slot *slot, QString *error) const;  // 用公钥哈希判断开发还是远程
    QString outputDirectory(QString *error) const;  // 取输出目录。空或建不出来则失败
    QString baseName(QString *error) const;         // 去掉用户多写的 .bin 或 .txt
    bool confirmOverwrite(const QStringList &paths);  // 目标已存在时问是否覆盖
    bool writeFile(const QString &path, const QByteArray &data, QString *error) const;  // 写完再读回核对

    Slot m_slots[4];
    QComboBox *m_product = nullptr;
    QLineEdit *m_versionS = nullptr;
    QLineEdit *m_versionN = nullptr;
    QRadioButton *m_dev = nullptr;
    QRadioButton *m_remote = nullptr;
    QSpinBox *m_family = nullptr;
    QSpinBox *m_customer = nullptr;
    QSpinBox *m_model = nullptr;
    QLineEdit *m_directory = nullptr;
    QLineEdit *m_fileName = nullptr;
    QPushButton *m_check = nullptr;
    QPushButton *m_signed = nullptr;
    QPushButton *m_v1 = nullptr;
    QPushButton *m_v2 = nullptr;
    QPlainTextEdit *m_log = nullptr;
    FwmpSigner *m_signer = nullptr;
    QTemporaryDir *m_temp = nullptr;
    Job m_job = Job::Check;
    int m_signSlot = -1;          // 正在签的槽位，-1 表示没有
    QVector<int> m_signQueue;     // 还没签名、等待 sign.bat 的槽位
    bool m_busy = false;
    bool m_signing = false;
    bool m_downloadBusy = false;
};

#endif
