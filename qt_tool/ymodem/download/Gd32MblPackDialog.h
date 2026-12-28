#ifndef GD32MBLPACKDIALOG_H
#define GD32MBLPACKDIALOG_H

#include <QDialog>
#include <QString>

class QCloseEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QRadioButton;

/**
 * GD32H737 MBL 封装窗口。选未封装 boot.bin、输出目录和文件名，
 * 调用 sign_kit/pack_secimage.py 生成 AN120 的封装文件和三份配套公钥文件。
 * 开发签名用 DEV-CCU-NS，远程签名用 RD0047-GD。不走 sign.bat，也不改装 MCUBoot 签名文件。
 */
class Gd32MblPackDialog : public QDialog
{
    Q_OBJECT

public:
    explicit Gd32MblPackDialog(QWidget *parent = nullptr);  // 建窗口并填回上次路径
    ~Gd32MblPackDialog() override;                           // 关掉时记下路径
    void setDownloadBusy(bool busy);                         // 下载进行中时停住创建按钮

signals:
    void packingChanged(bool running);  // 封装开始或结束。下载页据此停住烧录

protected:
    void changeEvent(QEvent *event) override;     // 语言切换时重写本窗口文字
    void closeEvent(QCloseEvent *event) override; // 关闭窗口前保存路径

private:
    void retranslateUi();          // 按当前语言重写本窗口文字
    void loadSettings();           // 打开时填回上次的 boot、目录和文件名
    void saveSettings() const;     // 把路径写入 QSettings
    void updateButtons();          // 忙或下载中时停住按钮
    void chooseBoot();             // 选择未封装的 MBL boot.bin
    void chooseDirectory();        // 选择输出目录
    void startPack();              // 检查输入后启动 pack_secimage.py
    void onPackFinished(int code); // 脚本结束，核对输出文件
    void fail(const QString &message);     // 记日志并提示失败
    void succeed(const QString &message);  // 记日志并提示成功
    void log(const QString &text);         // 往窗口日志追加一行
    QString packPython(const QString &kit) const;  // 找能跑封装脚本的 Python
    QString outputName() const;    // 用户填的文件名，空则用 SecImage.bin
    bool confirmOverwrite(const QStringList &paths);  // 目标已存在时问是否覆盖
    bool askDevPassword(QString *password);  // 开发封装前要口令。取消或空则失败

    QLabel *m_bootLabel = nullptr;
    QLineEdit *m_boot = nullptr;          // 未封装 MBL boot.bin
    QPushButton *m_bootBrowse = nullptr;
    QLabel *m_dirLabel = nullptr;
    QLineEdit *m_directory = nullptr;     // 输出目录
    QPushButton *m_dirBrowse = nullptr;
    QLabel *m_nameLabel = nullptr;
    QLineEdit *m_fileName = nullptr;      // 封装主文件名
    QRadioButton *m_dev = nullptr;        // 开发签名，本地 DEV-CCU-NS
    QRadioButton *m_remote = nullptr;     // 远程签名，RD0047-GD
    QPushButton *m_create = nullptr;      // 开始封装
    QPlainTextEdit *m_log = nullptr;      // 脚本输出
    QLabel *m_status = nullptr;           // 成功或失败
    QProcess *m_process = nullptr;        // 正在跑的 pack_secimage.py
    QString m_expected;                   // 这次应写出的封装文件
    bool m_busy = false;                  // 封装进程还在跑
    bool m_downloadBusy = false;          // 下载进行中
};

#endif
