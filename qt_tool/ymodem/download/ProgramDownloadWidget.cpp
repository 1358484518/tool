#include "ProgramDownloadWidget.h"

#include "DaObk.h"
#include "FwmpPack.h"
#include "FwmpCompressDialog.h"
#include "Gd32MblPackDialog.h"
#include "SettingsWidget.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSettings>
#include <QSizePolicy>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>

namespace {

const char kH573Dir[] = "windows-tfm-tools-h573";  // OBK 缺省公钥和输出仍从这里找
const int kLogLines = 2000;  // 日志框最多留这么多行，再写就丢掉最旧的
const qint64 kLogBytes = 1024 * 1024;  // 脚本输出文件超过这个大小就另起一个文件

QString appDir()  // 程序所在目录。整包移动时相对路径都相对这里
{
    return QDir(QCoreApplication::applicationDirPath()).absolutePath();
}

QString toolsRoot()  // windows-tfm-tools。程序旁边的那份优先，避免整包搬走后仍回到编译时的目录
{
    const QStringList starts = {QCoreApplication::applicationDirPath(), QDir::currentPath()};
    for (const QString &start : starts) {
        QDir dir(start);
        for (int i = 0; i < 8; ++i) {
            const QString candidate = dir.absoluteFilePath(QStringLiteral("windows-tfm-tools"));
            if (QDir(candidate).exists())
                return QDir(candidate).absolutePath();
            if (!dir.cdUp())
                break;
        }
    }
#ifdef TFM_TOOLS_DIR
    return QDir(QString::fromUtf8(TFM_TOOLS_DIR)).absolutePath();
#else
    return QString();
#endif
}

QString acsfParent()  // 含有 ACSF 的那一层。exe 旁边有 ACSF 就用它，da 也在这一层。没有才用编译时的源码目录
{
    const QString inside = QStringLiteral("G0/G0-test/windows-tfm-tools/flash_stm32h573.bat");
    const QString marker = QStringLiteral("ACSF/") + inside;
    const QString besideExe = QDir(appDir()).absoluteFilePath(marker);
    if (QFileInfo::exists(besideExe))
        return appDir();
#ifdef ACSF_DIR
    const QString compiled = QDir::cleanPath(QString::fromUtf8(ACSF_DIR));
    if (QFileInfo::exists(QDir(compiled).filePath(inside)))
        return QFileInfo(compiled).dir().absolutePath();
#endif
    return QString();
}

bool pathInside(const QString &root, const QString &absolute)  // absolute 是否落在 root 里面，用来决定能不能存相对路径
{
    if (root.isEmpty() || absolute.isEmpty())
        return false;
    const QString relative = QDir(root).relativeFilePath(absolute);
    return !QDir::isAbsolutePath(relative) && !relative.startsWith(QLatin1String(".."));
}

QString existingFile(const QString &root, const QString &relative)  // root 下这个相对路径存在就返回绝对路径
{
    if (root.isEmpty())
        return QString();
    const QString full = QDir(root).filePath(relative);
    return QFileInfo::exists(full) ? QFileInfo(full).absoluteFilePath() : QString();
}

QString factoryResetScript(const QString &name)  // 出厂设置 bat。程序目录优先，打包根目录其次，最后是当前这份
{
    const QString besideExe = QDir(appDir()).filePath(name);
    if (QFileInfo::exists(besideExe))
        return QFileInfo(besideExe).absoluteFilePath();
    const QString packaged = existingFile(acsfParent(), name);
    if (!packaged.isEmpty())
        return packaged;
    const QString given = QStringLiteral("C:/Users/13584/Desktop/stm32h5xx/qt_tmxpublic/") + name;
    if (QFileInfo::exists(given))
        return QFileInfo(given).absoluteFilePath();
    return QString();
}

QString packagedCopy(const QString &path)  // 旧绝对路径里的 ACSF 或 da 后半段，exe 旁边有同一份就改用那份
{
    const QString norm = QDir::fromNativeSeparators(path);
    const QStringList markers = {QStringLiteral("/ACSF/"), QStringLiteral("/da/")};
    for (const QString &marker : markers) {
        const int at = norm.indexOf(marker, 0, Qt::CaseInsensitive);
        if (at < 0)
            continue;
        const QString local = existingFile(appDir(), norm.mid(at + 1));
        if (!local.isEmpty())
            return local;
    }
    return QString();
}

QString storedScriptPath(const QString &path)  // 程序目录里存相对程序的路径；否则工具目录里存相对工具目录的路径
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty())
        return QString();
    if (!QDir::isAbsolutePath(trimmed))
        return QDir::fromNativeSeparators(QDir::cleanPath(trimmed));
    const QString absolute = QFileInfo(trimmed).absoluteFilePath();
    if (pathInside(appDir(), absolute))
        return QDir::fromNativeSeparators(QDir(appDir()).relativeFilePath(absolute));
    const QString root = toolsRoot();
    if (pathInside(root, absolute))
        return QDir::fromNativeSeparators(QDir(root).relativeFilePath(absolute));
    const QString acsf = acsfParent();
    if (pathInside(acsf, absolute))
        return QDir::fromNativeSeparators(QDir(acsf).relativeFilePath(absolute));
    return QDir::toNativeSeparators(absolute);
}

QString resolvedScriptPath(const QString &stored)  // 相对路径先按程序目录找，再按旁边的工具目录找；旧绝对路径失效时按标记再找
{
    const QString trimmed = stored.trimmed();
    if (trimmed.isEmpty())
        return QString();
    if (!QDir::isAbsolutePath(trimmed)) {
        const QString fromApp = existingFile(appDir(), trimmed);
        if (!fromApp.isEmpty())
            return fromApp;
        // 以前存的是相对 windows-tfm-tools 的路径。工具目录整份拷到程序旁边时仍能对上。
        const QString fromCopied = existingFile(QDir(appDir()).filePath(QStringLiteral("windows-tfm-tools")),
                                                 trimmed);
        if (!fromCopied.isEmpty())
            return fromCopied;
        const QString fromTools = existingFile(toolsRoot(), trimmed);
        if (!fromTools.isEmpty())
            return fromTools;
        const QString fromAcsf = existingFile(acsfParent(), trimmed);
        if (!fromAcsf.isEmpty())
            return fromAcsf;
        const QString copied = packagedCopy(trimmed);
        if (!copied.isEmpty())
            return copied;
        return QDir::toNativeSeparators(QDir::cleanPath(QDir(appDir()).filePath(trimmed)));
    }
    const QString copied = packagedCopy(trimmed);
    if (!copied.isEmpty())
        return copied;
    if (QFileInfo::exists(trimmed))
        return QFileInfo(trimmed).absoluteFilePath();
    const QString norm = QDir::fromNativeSeparators(trimmed);
    const QString marker = QStringLiteral("/windows-tfm-tools/");
    const int at = norm.indexOf(marker);
    if (at >= 0) {
        const QString recovered = resolvedScriptPath(norm.mid(at + marker.size()));
        if (QFileInfo::exists(recovered))
            return recovered;
    }
    return QDir::toNativeSeparators(trimmed);
}

QString dialogStartPath(const QString &shown)  // 文件框从输入框当前文字打开。找不到时不要退回程序目录
{
    const QString text = shown.trimmed();
    if (text.isEmpty())
        return QString();
    const QString path = QDir::fromNativeSeparators(text);
    if (QDir::isAbsolutePath(path))
        return QFileInfo(path).absoluteFilePath();
    const QString fromAcsf = existingFile(acsfParent(), path);
    if (!fromAcsf.isEmpty())
        return fromAcsf;
    if (!acsfParent().isEmpty())
        return QDir(acsfParent()).absoluteFilePath(path);
    return QFileInfo(path).absoluteFilePath();
}

QString textForPathEdit(const QString &path)  // 框里：程序目录内显示相对路径，外面的文件仍显示绝对路径
{
    const QString resolved = resolvedScriptPath(path);
    if (resolved.isEmpty())
        return QString();
    const QString absolute = QFileInfo(resolved).absoluteFilePath();
    if (pathInside(appDir(), absolute))
        return QDir::toNativeSeparators(QDir(appDir()).relativeFilePath(absolute));
    return QDir::toNativeSeparators(absolute);
}

QString downloadTempDir()  // 程序目录下的 tmp。每次下载先清空再放入这次的三个文件
{
    return QDir(appDir()).filePath(QStringLiteral("tmp"));
}

void removeDownloadTemp()
{
    QDir dir(downloadTempDir());
    if (dir.exists())
        dir.removeRecursively();
}

bool prepareDownloadTemp(QString *error)
{
    removeDownloadTemp();
    if (QDir().mkpath(downloadTempDir()))
        return true;
    if (error) {
        *error = QObject::tr("Cannot prepare temp directory: %1")
                     .arg(QDir::toNativeSeparators(downloadTempDir()));
    }
    return false;
}

bool copyIntoTemp(const QString &source, const QString &destName, QString *error)
{
    const QString dest = QDir(downloadTempDir()).filePath(destName);
    QFile::remove(dest);
    if (QFile::copy(source, dest))
        return true;
    if (error)
        *error = QObject::tr("Cannot copy file: %1").arg(QDir::toNativeSeparators(source));
    return false;
}

QString imageSideName(quint8 imageType)
{
    if (imageType == 0)
        return QStringLiteral("NS");
    if (imageType == 1)
        return QStringLiteral("S");
    return QString::number(imageType);
}

bool startsWithFwmp(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    return file.read(4) == QByteArrayLiteral("FWMP");
}

bool stageBoot(const QString &shown, QString *error, QString *log)
{
    const QString hex = resolvedScriptPath(shown);
    if (!QFileInfo::exists(hex)
            || QFileInfo(hex).suffix().compare(QLatin1String("hex"), Qt::CaseInsensitive) != 0) {
        if (error)
            *error = QObject::tr("Boot program must be a HEX file: %1").arg(shown);
        return false;
    }
    if (!copyIntoTemp(hex, QStringLiteral("bl2.hex"), error))
        return false;
    if (log) {
        *log = QObject::tr("Recognized as HEX boot: %1").arg(QDir::toNativeSeparators(hex));
        *log += QLatin1Char('\n');
        *log += QObject::tr("Copied %1 to %2").arg(QDir::toNativeSeparators(hex), QStringLiteral("bl2.hex"));
    }
    return true;
}

bool stageImage(const QString &shown, const QString &destName, quint8 expectedType,
                QString *error, QString *log)
{
    const QString src = resolvedScriptPath(shown);
    if (!QFileInfo::exists(src)) {
        if (error)
            *error = QObject::tr("Cannot find file: %1").arg(shown);
        return false;
    }
    const QString native = QDir::toNativeSeparators(src);
    const QString suffix = QFileInfo(src).suffix();
    const bool suffixBin = suffix.compare(QLatin1String("bin"), Qt::CaseInsensitive) == 0;
    const bool suffixFwmp = suffix.compare(QLatin1String("fwmp"), Qt::CaseInsensitive) == 0;
    const bool magic = startsWithFwmp(src);
    if (magic || suffixFwmp) {
        const QString recognized = QObject::tr("Recognized as packed firmware: %1").arg(native);
        FwmpPayload payload;
        QString packError;
        if (!readFwmpPayload(src, &payload, &packError)) {
            if (error)
                *error = recognized + QLatin1Char('\n') + packError;
            return false;
        }
        if (payload.imageType != expectedType) {
            if (error) {
                *error = recognized + QLatin1Char('\n')
                         + QObject::tr("This FWMP is %1, expected %2")
                               .arg(imageSideName(payload.imageType), imageSideName(expectedType));
            }
            return false;
        }
        const QString dest = QDir(downloadTempDir()).filePath(destName);
        QFile output(dest);
        if (!output.open(QIODevice::WriteOnly) || output.write(payload.bytes) != payload.bytes.size()) {
            if (error)
                *error = QObject::tr("Cannot write BIN: %1").arg(QDir::toNativeSeparators(dest));
            return false;
        }
        output.close();
        QString note = recognized + QLatin1Char('\n');
        note += QObject::tr("Unpacked %1 to %2").arg(native, destName);
        const qint64 expectedBytes = expectedType == 1 ? qint64(512) * 1024 : qint64(1024) * 1024;
        if (payload.bytes.size() != expectedBytes) {
            note += QLatin1Char('\n');
            note += expectedType == 1
                    ? QObject::tr("S firmware is %1 bytes, expected 512 KB").arg(payload.bytes.size())
                    : QObject::tr("NS firmware is %1 bytes, expected 1 MB").arg(payload.bytes.size());
        }
        if (log)
            *log = note;
        return true;
    }
    if (suffixBin) {
        if (!copyIntoTemp(src, destName, error))
            return false;
        if (log) {
            *log = QObject::tr("Recognized as BIN firmware: %1").arg(native);
            *log += QLatin1Char('\n');
            *log += QObject::tr("Copied %1 to %2").arg(native, destName);
        }
        return true;
    }
    if (error)
        *error = QObject::tr("Select a BIN or FWMP file: %1").arg(shown);
    return false;
}

void showPath(QLineEdit *edit, const QString &path)  // 把路径写进框，光标停在末尾
{
    const QString shown = textForPathEdit(path);
    if (edit->text() == shown)
        return;
    edit->setText(shown);
    edit->setCursorPosition(shown.size());
}

QString daFile(const QString &relative)  // 生成 OBK 时的缺省公钥和输出，对话框里还能改
{
    const QString stored = QString::fromLatin1(kH573Dir) + QLatin1Char('/')
                           + QStringLiteral("windows-tfm-tools/") + relative;
    return resolvedScriptPath(stored);
}

QString defaultCubeProg()  // 安装版编程器。启动时框是空的，就填这个
{
    const QString installed = QStringLiteral(
        "C:/Program Files/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/STM32_Programmer_CLI.exe");
    if (!QFileInfo::exists(installed))
        return QString();
    return QDir::toNativeSeparators(installed);
}

QString factoryDaFile(const QString &name)  // 程序旁边 DA-FACTORY-zephyr 里的出厂密钥
{
    const QString relative = QStringLiteral("DA-FACTORY-zephyr/") + name;
    const QString full = existingFile(acsfParent(), relative);
    if (!full.isEmpty())
        return full;
    if (!acsfParent().isEmpty())
        return QDir(acsfParent()).filePath(relative);
    return QDir::toNativeSeparators(relative);
}

} // namespace

ProgramDownloadWidget::ProgramDownloadWidget(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
    loadSettings();
    eachRow([this](ImageRow *row) {
        connect(row->chooseBoot, &QPushButton::clicked, this, [this, row]() {
            chooseImage(row->boot, tr("Select Boot"), tr("HEX Files (*.hex)"),
                        QStringList() << QStringLiteral("hex"));
        });
        connect(row->chooseSecure, &QPushButton::clicked, this, [this, row]() {
            chooseImage(row->secure, tr("Select Secure Program"), tr("BIN and FWMP (*.bin *.fwmp)"),
                        QStringList() << QStringLiteral("bin") << QStringLiteral("fwmp"));
        });
        connect(row->chooseApp, &QPushButton::clicked, this, [this, row]() {
            chooseImage(row->app, tr("Select Application"), tr("BIN and FWMP (*.bin *.fwmp)"),
                        QStringList() << QStringLiteral("bin") << QStringLiteral("fwmp"));
        });
        connect(row->download, &QPushButton::clicked, this, [this, row]() { runDownload(row); });
        QLineEdit *edits[] = {row->boot, row->secure, row->app};
        for (QLineEdit *edit : edits) {
            if (!edit)
                continue;
            connect(edit, &QLineEdit::editingFinished, this, [this, edit]() {
                showPath(edit, edit->text());
                saveSettings();
            });
        }
    });
    connect(m_chooseKey, &QPushButton::clicked, this, [this]() {
        chooseImage(m_key, tr("Select Public Key"),
                    tr("PEM Files (*.pem)"),
                    QStringList() << QStringLiteral("pem"));
    });
    connect(m_daClose, &QPushButton::clicked, this, &ProgramDownloadWidget::runDaClose);
    connect(m_choosePriv, &QPushButton::clicked, this, [this]() {
        chooseImage(m_priv, tr("Select Private Key"),
                    tr("PEM Files (*.pem)"),
                    QStringList() << QStringLiteral("pem"));
    });
    connect(m_chooseCert, &QPushButton::clicked, this, [this]() {
        chooseImage(m_cert, tr("Select Certificate Chain"),
                    tr("B64 Files (*.b64)"),
                    QStringList() << QStringLiteral("b64"));
    });
    connect(m_leaf, &QRadioButton::toggled, this, [this](bool checked) {
        if (!checked)
            return;
        showDaMaterial(true);
        saveSettings();
    });
    connect(m_intermediate, &QRadioButton::toggled, this, [this](bool checked) {
        if (!checked)
            return;
        showDaMaterial(false);
        saveSettings();
    });
    connect(m_erase, &QPushButton::clicked, this, &ProgramDownloadWidget::runErase);
    connect(m_regress, &QPushButton::clicked, this, &ProgramDownloadWidget::runDaRegression);
    QLineEdit *daEdits[] = {m_key, m_priv, m_cert};
    for (QLineEdit *edit : daEdits) {
        connect(edit, &QLineEdit::editingFinished, this, [this, edit]() {
            showPath(edit, edit->text());
            saveSettings();
        });
    }
    connect(m_changeCube, &QPushButton::clicked, this, &ProgramDownloadWidget::chooseCubeProg);
    connect(m_defaultCube, &QPushButton::clicked, this, &ProgramDownloadWidget::useDefaultCube);
    connect(m_cubeProg, &QLineEdit::editingFinished, this, [this]() {
        showPath(m_cubeProg, m_cubeProg->text());
        saveSettings();
    });
    connect(m_genObk, &QPushButton::clicked, this, &ProgramDownloadWidget::generateDaObk);
    connect(m_inspectPackage, &QPushButton::clicked, this, &ProgramDownloadWidget::inspectPackage);
    connect(m_restoreFirmware, &QPushButton::clicked, this, &ProgramDownloadWidget::restoreFirmware);
    connect(m_signPack, &QPushButton::clicked, this, &ProgramDownloadWidget::signAndPack);
    connect(m_gd32Mbl, &QPushButton::clicked, this, &ProgramDownloadWidget::createGd32Mbl);
    connect(m_signPackZip, &QPushButton::clicked, this, &ProgramDownloadWidget::signPackCompress);
    connect(m_chipReset, &QPushButton::clicked, this, &ProgramDownloadWidget::runChipReset);
    connect(m_h573Factory, &QPushButton::clicked, this, &ProgramDownloadWidget::runH573Factory);
    connect(m_h5f4Factory, &QPushButton::clicked, this, &ProgramDownloadWidget::runH5f4Factory);
    connect(m_productFilter, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyProductFilter();
        saveSettings();
    });
    connect(m_featureExtend, &QCheckBox::toggled, this, [this](bool checked) {
        applyFeatureExtend(checked);
        saveSettings();
    });
    connect(m_clearLog, &QPushButton::clicked, m_log, &QPlainTextEdit::clear);
}

ProgramDownloadWidget::~ProgramDownloadWidget()
{
    saveSettings();
    if (m_process) {
        m_process->blockSignals(true);
        m_process->kill();
        m_process->waitForFinished(1000);
    }
    removeDownloadTemp();
    delete m_outputLog;
}

void ProgramDownloadWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(8);

    auto *cubeRow = new QHBoxLayout();
    cubeRow->setSpacing(8);
    m_cubeLabel = new QLabel(this);
    m_cubeProg = new QLineEdit(this);
    m_changeCube = new QPushButton(this);
    m_defaultCube = new QPushButton(this);
    cubeRow->addWidget(m_cubeLabel);
    cubeRow->addWidget(m_cubeProg, 1);
    cubeRow->addWidget(m_changeCube);
    cubeRow->addWidget(m_defaultCube);
    root->addLayout(cubeRow);

    auto *obkRow = new QHBoxLayout();
    m_genObk = new QPushButton(this);
    m_inspectPackage = new QPushButton(this);
    m_restoreFirmware = new QPushButton(this);
    m_signPack = new QPushButton(this);
    m_gd32Mbl = new QPushButton(this);
    m_signPackZip = new QPushButton(this);
    m_chipReset = new QPushButton(this);
    m_h573Factory = new QPushButton(this);
    m_h5f4Factory = new QPushButton(this);
    m_productLabel = new QLabel(this);
    m_productFilter = new QComboBox(this);
    m_productFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_featureExtend = new QCheckBox(this);
    m_featureTools = new QWidget(this);
    auto *tools = new QHBoxLayout(m_featureTools);
    tools->setContentsMargins(0, 0, 0, 0);
    tools->setSpacing(obkRow->spacing());
    auto addRule = [tools]() {
        auto *rule = new QFrame(tools->parentWidget());
        rule->setFrameShape(QFrame::VLine);
        rule->setFrameShadow(QFrame::Sunken);
        tools->addWidget(rule);
    };
    auto *leadRule = new QFrame(this);
    leadRule->setFrameShape(QFrame::VLine);
    leadRule->setFrameShadow(QFrame::Sunken);
    obkRow->addWidget(m_productLabel);
    obkRow->addWidget(m_productFilter);
    obkRow->addWidget(leadRule);
    obkRow->addWidget(m_h573Factory);
    obkRow->addWidget(m_h5f4Factory);
    auto *factoryRule = new QFrame(this);
    factoryRule->setFrameShape(QFrame::VLine);
    factoryRule->setFrameShadow(QFrame::Sunken);
    obkRow->addWidget(factoryRule);
    obkRow->addWidget(m_featureExtend);
    addRule();
    tools->addWidget(m_genObk);
    addRule();
    tools->addWidget(m_inspectPackage);
    tools->addWidget(m_restoreFirmware);
    tools->addWidget(m_signPack);
    tools->addWidget(m_gd32Mbl);
    tools->addWidget(m_signPackZip);
    addRule();
    tools->addWidget(m_chipReset);
    m_featureTools->setVisible(false);
    obkRow->addWidget(m_featureTools);
    obkRow->addStretch();
    root->addLayout(obkRow);

    configureProduct(&m_products[0], QStringLiteral("G0"), QStringLiteral("g0"),
                     QStringLiteral("G0"), QStringLiteral("flash_stm32h573"));
    configureProduct(&m_products[1], QStringLiteral("RAT"), QStringLiteral("rat"),
                     QStringLiteral("RAT"), QStringLiteral("flash_stm32h573"));
    configureProduct(&m_products[2], QStringLiteral("RD0047"), QStringLiteral("rd0047"),
                     QStringLiteral("RD0047"), QStringLiteral("flash_stm32h573"));
    configureProduct(&m_products[3], QStringLiteral("RD0050"), QStringLiteral("rd0050"),
                     QStringLiteral("RD0050"), QStringLiteral("flash_stm32h573"));
    configureProduct(&m_products[4], QStringLiteral("EAW"), QStringLiteral("eaw"),
                     QStringLiteral("EAW"), QStringLiteral("flash_stm32h573"));
    configureProduct(&m_products[5], QStringLiteral("SECC"), QStringLiteral("secc"),
                     QStringLiteral("SECC"), QStringLiteral("flash_stm32h5f4"));

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *host = new QWidget(scroll);
    host->setStyleSheet(QStringLiteral(
        "QPushButton#drawerHeader {"
        " text-align: left; padding: 8px 12px; font-weight: 600;"
        " background: #f4f7fb; border: 1px solid #c5d0de; border-radius: 6px;"
        "}"
        "QPushButton#drawerHeader:checked {"
        " background: #e7eef8; border-bottom-left-radius: 0; border-bottom-right-radius: 0; border-bottom: none;"
        "}"
        "QWidget#drawerBody {"
        " background: #ffffff; border: 1px solid #c5d0de; border-top: none;"
        " border-bottom-left-radius: 6px; border-bottom-right-radius: 6px;"
        "}"));
    auto *drawers = new QVBoxLayout(host);
    drawers->setContentsMargins(0, 0, 0, 0);
    drawers->setSpacing(6);
    scroll->setWidget(host);
    for (int i = 0; i < kProductCount; ++i) {
        QWidget *body = addDrawer(drawers, &m_products[i].header, m_products[i].name, i == 0);
        m_products[i].body = body;
        ImageRow *rows[] = {&m_products[i].test, &m_products[i].debug, &m_products[i].release};
        for (ImageRow *row : rows)
            buildImageRow(row, body);
    }
    drawers->addStretch();
    root->addWidget(scroll, 1);

    m_daTitle = new QLabel(this);
    m_daTitle->setObjectName(QStringLiteral("daTitle"));
    m_daTitle->setStyleSheet(QStringLiteral(
        "QLabel#daTitle {"
        " padding: 8px 12px; font-weight: 600;"
        " background: #e7eef8; border: 1px solid #c5d0de; border-bottom: none;"
        " border-top-left-radius: 6px; border-top-right-radius: 6px;"
        "}"));
    m_daBody = new QWidget(this);
    m_daBody->setObjectName(QStringLiteral("drawerBody"));
    m_daBody->setStyleSheet(QStringLiteral(
        "QWidget#drawerBody {"
        " background: #ffffff; border: 1px solid #c5d0de; border-top: none;"
        " border-bottom-left-radius: 6px; border-bottom-right-radius: 6px;"
        "}"));
    auto *daLayout = new QVBoxLayout(m_daBody);
    daLayout->setContentsMargins(10, 8, 10, 10);
    daLayout->setSpacing(8);
    buildDaRow(m_daBody);
    root->addWidget(m_daTitle);
    root->addWidget(m_daBody);

    auto *logBar = new QHBoxLayout();
    m_clearLog = new QPushButton(this);
    logBar->addWidget(m_clearLog);
    logBar->addStretch();
    root->addLayout(logBar);

    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(kLogLines);
    m_log->setMinimumHeight(160);
    m_log->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    root->addWidget(m_log, 1);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(m_statusLabel);
    retranslateUi();
    applyFeatureExtend(false);
}

void ProgramDownloadWidget::configureProduct(ProductPane *pane, const QString &name, const QString &prefix,
                                               const QString &folder, const QString &script)
{
    pane->name = name;
    auto fill = [&](ImageRow *row, const char *kind, const char *variant, const QString &arg, bool release) {
        row->bootKey = prefix + QLatin1String(kind) + QLatin1String("Boot");
        row->secureKey = prefix + QLatin1String(kind) + QLatin1String("Secure");
        row->appKey = prefix + QLatin1String(kind) + QLatin1String("App");
        row->scriptArg = arg;
        row->chainDa = release;
        const QString base = QStringLiteral("ACSF/%1/%1-%2/windows-tfm-tools/").arg(folder, QLatin1String(variant));
        row->defaultScript = base + script + (release ? QStringLiteral("_release.bat") : QStringLiteral(".bat"));
        row->defaultBoot = base + QLatin1String(variant) + QStringLiteral("/bl2.hex");
        row->defaultSecure = base + QLatin1String(variant) + QStringLiteral("/tfm_s_signed.bin");
        row->defaultApp = base + QLatin1String(variant) + QStringLiteral("/tfm_ns_signed.bin");
    };
    fill(&pane->test, "Test", "test", QStringLiteral("test"), false);
    fill(&pane->debug, "Debug", "prod", QStringLiteral("prod"), false);
    fill(&pane->release, "Release", "release", QString(), true);
}

QWidget *ProgramDownloadWidget::addDrawer(QVBoxLayout *host, QPushButton **headerOut, const QString &title, bool open)
{
    QWidget *owner = host->parentWidget();
    auto *header = new QPushButton(owner);
    header->setCheckable(true);
    header->setObjectName(QStringLiteral("drawerHeader"));
    header->setCursor(Qt::PointingHandCursor);
    header->setProperty("drawerTitle", title);
    header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *body = new QWidget(owner);
    body->setObjectName(QStringLiteral("drawerBody"));
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(10, 8, 10, 10);
    layout->setSpacing(8);
    host->addWidget(header);
    host->addWidget(body);
    connect(header, &QPushButton::toggled, this, [header, body](bool checked) {
        body->setVisible(checked);
        const QString text = header->property("drawerTitle").toString();
        header->setText((checked ? QStringLiteral("▼  ") : QStringLiteral("▶  ")) + text);
    });
    header->setChecked(open);
    body->setVisible(header->isChecked());
    header->setText((header->isChecked() ? QStringLiteral("▼  ") : QStringLiteral("▶  ")) + title);
    *headerOut = header;
    return body;
}

void ProgramDownloadWidget::eachRow(const std::function<void(ImageRow *)> &fn)
{
    for (ProductPane &pane : m_products) {
        fn(&pane.test);
        fn(&pane.debug);
        fn(&pane.release);
    }
}

void ProgramDownloadWidget::applyFeatureExtend(bool shown)
{
    m_featureTools->setVisible(shown);
    m_daTitle->setVisible(true);
    m_daBody->setVisible(true);
    m_eraseRow->setVisible(!shown);
    m_daDetail->setVisible(shown);
    eachRow([shown](ImageRow *row) {
        if (!row->chainDa) {
            if (row->host)
                row->host->setVisible(shown);
            return;
        }
        for (QWidget *part : row->extendParts)
            part->setVisible(shown);
    });
}

void ProgramDownloadWidget::applyProductFilter()
{
    const int index = m_productFilter->currentIndex();
    const bool showAll = index < 0 || index >= kProductCount;
    for (int i = 0; i < kProductCount; ++i) {
        const bool show = showAll || i == index;
        m_products[i].header->setVisible(show);
        m_products[i].body->setVisible(show && m_products[i].header->isChecked());
    }
}

void ProgramDownloadWidget::refreshDrawers()
{
    auto paint = [](QPushButton *header) {
        if (!header)
            return;
        const QString title = header->property("drawerTitle").toString();
        header->setText((header->isChecked() ? QStringLiteral("▼  ") : QStringLiteral("▶  ")) + title);
    };
    for (ProductPane &pane : m_products)
        paint(pane.header);
}

void ProgramDownloadWidget::buildImageRow(ImageRow *row, QWidget *parent)
{
    auto *host = new QWidget(parent);
    row->host = host;
    auto *outer = new QVBoxLayout(host);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(8);
    auto *line = new QHBoxLayout();
    line->setSpacing(8);
    outer->addLayout(line);
    row->title = new QLabel(host);
    line->addWidget(row->title);

    auto addRule = [host, line]() {
        auto *rule = new QFrame(host);
        rule->setFrameShape(QFrame::VLine);
        rule->setFrameShadow(QFrame::Sunken);
        line->addWidget(rule);
        return rule;
    };
    auto addPath = [host, line](QLabel *&label, QLineEdit *&edit, QPushButton *&button) {
        label = new QLabel(host);
        edit = new QLineEdit(host);
        button = new QPushButton(host);
        line->addWidget(label);
        line->addWidget(edit, 1);
        line->addWidget(button);
    };
    QFrame *ruleBoot = addRule();
    addPath(row->bootLabel, row->boot, row->chooseBoot);
    QFrame *ruleSecure = addRule();
    addPath(row->secureLabel, row->secure, row->chooseSecure);
    QFrame *ruleApp = addRule();
    addPath(row->appLabel, row->app, row->chooseApp);

    row->download = new QPushButton(host);
    line->addWidget(row->download);
    if (row->chainDa) {
        const QWidget *parts[] = {
            row->title, ruleBoot,
            row->bootLabel, row->boot, row->chooseBoot, ruleSecure,
            row->secureLabel, row->secure, row->chooseSecure, ruleApp,
        };
        for (const QWidget *part : parts)
            row->extendParts.append(const_cast<QWidget *>(part));
    }
    auto *underline = new QFrame(host);
    underline->setFrameShape(QFrame::HLine);
    underline->setFrameShadow(QFrame::Sunken);
    outer->addWidget(underline);
    static_cast<QVBoxLayout *>(parent->layout())->addWidget(host);
}

void ProgramDownloadWidget::buildDaRow(QWidget *parent)
{
    auto *groupLayout = static_cast<QVBoxLayout *>(parent->layout());
    m_eraseRow = new QWidget(parent);
    auto *eraseLine = new QHBoxLayout(m_eraseRow);
    eraseLine->setContentsMargins(0, 0, 0, 0);
    eraseLine->setSpacing(8);
    m_erase = new QPushButton(m_eraseRow);
    m_eraseHint = new QLabel(m_eraseRow);
    m_eraseHint->setWordWrap(true);
    m_eraseHint->setAlignment(Qt::AlignCenter);
    m_eraseHint->setStyleSheet(QStringLiteral("QLabel { color: #ff0000; font-size: 18px; font-weight: 700; }"));
    eraseLine->addWidget(m_eraseHint, 1);
    eraseLine->addWidget(m_erase);
    groupLayout->addWidget(m_eraseRow);

    m_daDetail = new QWidget(parent);
    auto *detailLayout = new QVBoxLayout(m_daDetail);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    detailLayout->setSpacing(8);
    auto *keyLine = new QHBoxLayout();
    keyLine->setSpacing(8);
    m_keyLabel = new QLabel(parent);
    m_key = new QLineEdit(parent);
    m_chooseKey = new QPushButton(parent);
    m_daClose = new QPushButton(parent);
    keyLine->addWidget(m_keyLabel);
    keyLine->addWidget(m_key, 1);
    keyLine->addWidget(m_chooseKey);
    keyLine->addWidget(m_daClose);
    detailLayout->addLayout(keyLine);

    auto *rule = new QFrame(m_daDetail);
    rule->setFrameShape(QFrame::HLine);
    rule->setFrameShadow(QFrame::Sunken);
    detailLayout->addWidget(rule);

    auto *regLine = new QHBoxLayout();
    regLine->setSpacing(8);
    m_levelGroup = new QButtonGroup(this);
    m_leaf = new QRadioButton(parent);
    m_intermediate = new QRadioButton(parent);
    m_levelGroup->addButton(m_leaf);
    m_levelGroup->addButton(m_intermediate);
    m_leaf->setChecked(true);
    m_privLabel = new QLabel(parent);
    m_priv = new QLineEdit(parent);
    m_choosePriv = new QPushButton(parent);
    m_certLabel = new QLabel(parent);
    m_cert = new QLineEdit(parent);
    m_chooseCert = new QPushButton(parent);
    m_regress = new QPushButton(parent);
    regLine->addWidget(m_leaf);
    regLine->addWidget(m_intermediate);
    regLine->addWidget(m_privLabel);
    regLine->addWidget(m_priv, 1);
    regLine->addWidget(m_choosePriv);
    regLine->addWidget(m_certLabel);
    regLine->addWidget(m_cert, 1);
    regLine->addWidget(m_chooseCert);
    regLine->addWidget(m_regress);
    detailLayout->addLayout(regLine);
    groupLayout->addWidget(m_daDetail);
}

void ProgramDownloadWidget::showDaMaterial(bool leaf)
{
    if (leaf) {
        showPath(m_priv, factoryDaFile(QStringLiteral("leaf.key.pem")));
        showPath(m_cert, factoryDaFile(QStringLiteral("cert_leaf_chain.b64")));
        return;
    }
    const QString dir = QStringLiteral(
        "C:/Users/13584/Desktop/stm32h5xx/STM32CubeH5-1.7.0/Projects/STM32H573I-DK/ROT_Provisioning/DA");
    showPath(m_priv, QDir(dir).filePath(QStringLiteral("Keys/key_2_intermediate.pem")));
    showPath(m_cert, QDir(dir).filePath(QStringLiteral("Certificates/cert_intermediate_chain.b64")));
}

QString ProgramDownloadWidget::pickExistingFile(QLineEdit *edit, const QString &title, const QString &filter)
{
    // 每次都读输入框当前文字。框里改过路径，下一次就从新路径打开。
    const QFileInfo info(dialogStartPath(edit->text()));
    QString dir = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
    while (!dir.isEmpty() && !QDir(dir).exists()) {
        const QString parent = QFileInfo(dir).dir().absolutePath();
        if (parent == dir)
            break;
        dir = parent;
    }
    if (!QDir(dir).exists())
        dir = appDir();
    // 系统文件框会记住上次打开的目录，不跟着输入框走。这里用 Qt 自己的文件框。
    QFileDialog dialog(this, title, dir, filter);
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setDirectory(dir);
    if (!info.isDir() && !info.fileName().isEmpty() && QDir(info.absolutePath()).exists())
        dialog.selectFile(info.fileName());
    if (dialog.exec() != QDialog::Accepted)
        return QString();
    const QStringList files = dialog.selectedFiles();
    return files.isEmpty() ? QString() : files.first();
}

void ProgramDownloadWidget::appendLog(const QString &text)
{
    if (!m_log || text.isEmpty())
        return;
    QString chunk = text;
    chunk.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    chunk.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    m_log->moveCursor(QTextCursor::End);
    m_log->insertPlainText(chunk);
    m_log->ensureCursorVisible();
    writeOutputLog(chunk);
}

QString ProgramDownloadWidget::outputLogDir() const
{
    return SettingsWidget::logDirectory();
}

void ProgramDownloadWidget::writeOutputLog(const QString &text)
{
    const QByteArray bytes = text.toUtf8();
    if (bytes.isEmpty())
        return;
    const bool rotate = !m_outputLog || !m_outputLog->isOpen() || m_outputLog->size() >= kLogBytes;
    if (rotate) {
        delete m_outputLog;
        m_outputLog = nullptr;
        const QDir dir(outputLogDir());
        if (!dir.exists())
            QDir().mkpath(dir.absolutePath());
        QString path;
        const QFileInfoList files = dir.entryInfoList(
            QStringList() << QStringLiteral("script_output_*.log"),
            QDir::Files, QDir::Time | QDir::Reversed);
        if (!files.isEmpty() && files.first().size() < kLogBytes)
            path = files.first().absoluteFilePath();
        if (path.isEmpty()) {
            const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
            for (int n = 0; n < 100; ++n) {
                const QString name = n == 0
                    ? QStringLiteral("script_output_%1.log").arg(stamp)
                    : QStringLiteral("script_output_%1_%2.log").arg(stamp).arg(n);
                const QString candidate = dir.absoluteFilePath(name);
                if (!QFileInfo::exists(candidate)) {
                    path = candidate;
                    break;
                }
            }
        }
        if (path.isEmpty())
            return;
        const bool existed = QFileInfo::exists(path) && QFileInfo(path).size() > 0;
        m_outputLog = new QFile(path);
        if (!m_outputLog->open(QIODevice::WriteOnly | QIODevice::Append)) {
            delete m_outputLog;
            m_outputLog = nullptr;
            return;
        }
        if (!existed)
            m_outputLog->write("\xEF\xBB\xBF");
    }
    m_outputLog->write(bytes);
    m_outputLog->flush();
}

void ProgramDownloadWidget::pollScriptLog()
{
    if (m_scriptLogFile.isEmpty()) {
        QDir dir(m_scriptLogDir);
        const QFileInfoList files = dir.entryInfoList(
            QStringList() << m_logGlob,
            QDir::Files, QDir::Time | QDir::Reversed);
        for (const QFileInfo &info : files) {
            if (info.lastModified().toMSecsSinceEpoch() + 2000 < m_runStartedMs)
                continue;
            m_scriptLogFile = info.absoluteFilePath();
            m_scriptLogOffset = 0;
            break;
        }
    }
    if (m_scriptLogFile.isEmpty())
        return;
    QFile file(m_scriptLogFile);
    if (!file.open(QIODevice::ReadOnly))
        return;
    if (file.size() < m_scriptLogOffset)
        m_scriptLogOffset = 0;
    if (!file.seek(m_scriptLogOffset))
        return;
    const QByteArray chunk = file.readAll();
    m_scriptLogOffset = file.pos();
    if (chunk.isEmpty())
        return;
    const QString text = QString::fromLocal8Bit(chunk);
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(QLatin1String("[FAIL]")) || trimmed.startsWith(QLatin1String("Failed:")))
            m_scriptFailed = true;
        if (trimmed.startsWith(QLatin1String("Failed:")))
            m_failStep = trimmed.mid(int(QStringLiteral("Failed:").size())).trimmed();
        if (trimmed.contains(QLatin1String("No debug probe detected"), Qt::CaseInsensitive))
            m_noDebugProbe = true;
    }
    appendLog(text);
}

void ProgramDownloadWidget::showProcessOutput()
{
    if (!m_process)
        return;
    const QByteArray raw = m_process->readAllStandardOutput();
    if (raw.isEmpty())
        return;
    // 使用 flash_stm32h573 的产品脚本自己写 flash_*.log，页面已经在跟那个文件。再显示管道会重复一遍。
    // SECC 的脚本不写这个文件，进度只在标准输出里。
    if (!m_scriptLogFile.isEmpty())
        return;
    const QString text = QString::fromLocal8Bit(raw);
    if (text.contains(QLatin1String("#< CLIXML")) || text.contains(QLatin1String("<Objs ")))
        return;
    QString flat = text;
    flat.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    flat.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = flat.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(QLatin1String("[FAIL]")) || trimmed.startsWith(QLatin1String("FAILED at:")))
            m_scriptFailed = true;
        if (trimmed.startsWith(QLatin1String("FAILED at:")))
            m_failStep = trimmed.mid(int(QStringLiteral("FAILED at:").size())).trimmed();
        if (trimmed.startsWith(QLatin1String("Failed:"))) {
            m_scriptFailed = true;
            m_failStep = trimmed.mid(int(QStringLiteral("Failed:").size())).trimmed();
        }
        if (trimmed.contains(QLatin1String("No debug probe detected"), Qt::CaseInsensitive))
            m_noDebugProbe = true;
    }
    appendLog(text);
}

void ProgramDownloadWidget::setDownloadRunning(bool running)
{
    eachRow([running](ImageRow *row) { row->download->setEnabled(!running); });
    m_h573Factory->setEnabled(!running);
    m_h5f4Factory->setEnabled(!running);
    m_chipReset->setEnabled(!running);
    if (m_signPackDialog)
        m_signPackDialog->setDownloadBusy(running);
    if (m_gd32MblDialog)
        m_gd32MblDialog->setDownloadBusy(running);
    if (m_compressDialog)
        m_compressDialog->setDownloadBusy(running);
    m_key->setEnabled(!running);
    m_chooseKey->setEnabled(!running);
    m_daClose->setEnabled(!running);
    m_leaf->setEnabled(!running);
    m_intermediate->setEnabled(!running);
    m_priv->setEnabled(!running);
    m_choosePriv->setEnabled(!running);
    m_cert->setEnabled(!running);
    m_chooseCert->setEnabled(!running);
    m_regress->setEnabled(!running);
    m_erase->setEnabled(!running);
}

void ProgramDownloadWidget::showRunStatus(const QString &result, bool ok)
{
    const qint64 ms = QDateTime::currentMSecsSinceEpoch() - m_runStartedMs;
    m_statusLabel->setText(tr("%1 %2 Time %3").arg(m_runTitle, result, formatElapsed(ms)));
    m_statusLabel->setStyleSheet(ok ? QStringLiteral("QLabel { color: #2e7d32; }")
                                     : QStringLiteral("QLabel { color: #c62828; }"));
}

QString ProgramDownloadWidget::formatElapsed(qint64 ms) const
{
    if (ms < 0)
        ms = 0;
    if (ms < 60000)
        return tr("%1 s").arg(QString::number(ms / 1000.0, 'f', 1));
    const int seconds = int(ms / 1000);
    return tr("%1 min %2 s").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

bool ProgramDownloadWidget::warnRd0047Program(const QString &appText)
{
    struct Hint {
        const char *path;
        const char *settingsKey;
    };
    const Hint hints[] = {
        {"C:/Users/13584/Desktop/stm32h5xx/tool/qt_tool/ACSF/RD0047/RD0047-test/windows-tfm-tools/test/tfm_ns_signed.bin",
         "hideRd0047TestHint"},
        {"C:/Users/13584/Desktop/stm32h5xx/tool/qt_tool/ACSF/RD0047/RD0047-prod/windows-tfm-tools/prod/tfm_ns_signed.bin",
         "hideRd0047DebugHint"},
        {"C:/Users/13584/Desktop/stm32h5xx/tool/qt_tool/ACSF/RD0047/RD0047-release/windows-tfm-tools/release/tfm_ns_signed.bin",
         "hideRd0047ReleaseHint"},
    };
    const QString actual = QDir::fromNativeSeparators(QDir::cleanPath(
        QFileInfo(resolvedScriptPath(appText)).absoluteFilePath()));
    const Hint *hit = nullptr;
    for (const Hint &hint : hints) {
        const QString expected = QDir::cleanPath(QString::fromLatin1(hint.path));
        if (actual.compare(expected, Qt::CaseInsensitive) == 0) {
            hit = &hint;
            break;
        }
    }
    if (!hit)
        return true;
    QSettings settings;
    settings.beginGroup(QStringLiteral("ProgramDownload"));
    if (settings.value(QString::fromLatin1(hit->settingsKey)).toBool())
        return true;
    QMessageBox box(QMessageBox::Information, tr("Download"), tr("This is a test program."),
                    QMessageBox::Ok | QMessageBox::Cancel, this);
    box.setDefaultButton(QMessageBox::Cancel);
    if (QAbstractButton *ok = box.button(QMessageBox::Ok))
        ok->setText(tr("OK"));
    if (QAbstractButton *cancel = box.button(QMessageBox::Cancel))
        cancel->setText(tr("Cancel"));
    auto *again = new QCheckBox(tr("Do not show this again."), &box);
    box.setCheckBox(again);
    const int choice = box.exec();
    if (again->isChecked())
        settings.setValue(QString::fromLatin1(hit->settingsKey), true);
    return choice == QMessageBox::Ok;
}

void ProgramDownloadWidget::runDownload(const ImageRow *row)
{
    if (m_process)
        return;
    if (!warnRd0047Program(row->app->text()))
        return;
    m_runTitle = row->title ? row->title->text() : tr("Download");
    m_boxTitle = tr("Download");
    m_sendEnter = true;
    m_logGlob = QStringLiteral("flash_*.log");
    m_runStartedMs = QDateTime::currentMSecsSinceEpoch();
    m_statusLabel->setText(tr("%1 downloading").arg(m_runTitle));
    m_statusLabel->setStyleSheet(QStringLiteral("QLabel { color: #e65100; }"));
    const QString script = existingFile(acsfParent(), row->defaultScript);
    if (script.isEmpty()) {
        const QString message = tr("Cannot find script: %1").arg(row->defaultScript);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, tr("Download"), message);
        return;
    }
    if (row->chainDa) {
        const QString key = resolvedScriptPath(m_key->text());
        QString keyError;
        if (!QFileInfo::exists(key)) {
            keyError = tr("Cannot find file: %1").arg(m_key->text());
        } else {
            DaObk::Error obkError = DaObk::Error::Ok;
            if (DaObk::fromPublicKey(key, 0x00005077, 1, &obkError).isEmpty()) {
                if (obkError == DaObk::Error::Read)
                    keyError = tr("Cannot read key: %1").arg(key);
                else if (obkError == DaObk::Error::Pem)
                    keyError = tr("PEM has no Base64: %1").arg(key);
                else
                    keyError = tr("Not a P-256 uncompressed public key");
            }
        }
        if (!keyError.isEmpty()) {
            appendLog(keyError + QLatin1Char('\n'));
            showRunStatus(keyError, false);
            QMessageBox::warning(this, tr("DA Authentication"), keyError);
            return;
        }
    }
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString cubeText = m_cubeProg->text().trimmed();
    if (!cubeText.isEmpty()) {
        const QString cli = resolvedScriptPath(cubeText);
        if (!QFileInfo::exists(cli)) {
            const QString message = tr("Cannot find CubeProgrammer: %1").arg(cubeText);
            appendLog(message + QLatin1Char('\n'));
            showRunStatus(message, false);
            QMessageBox::warning(this, tr("Download"), message);
            return;
        }
        // 脚本先查自己写的三个目录。都没有时，where 会用到这里放在 PATH 前面的目录。
        const QString binDir = QDir::toNativeSeparators(QFileInfo(cli).absolutePath());
        env.insert(QStringLiteral("PATH"), binDir + QLatin1Char(';') + env.value(QStringLiteral("PATH")));
    }
    // SECC 脚本外层会 pause 等按键。设了这个变量就直接烧录，页面不用等那一下。
    env.insert(QStringLiteral("H5F4_INNER"), QStringLiteral("1"));
    QString stageError;
    QString bootLog;
    QString secureLog;
    QString appLog;
    if (!prepareDownloadTemp(&stageError)
            || !stageBoot(row->boot->text(), &stageError, &bootLog)
            || !stageImage(row->secure->text(), QStringLiteral("tfm_s_signed.bin"), 1, &stageError, &secureLog)
            || !stageImage(row->app->text(), QStringLiteral("tfm_ns_signed.bin"), 0, &stageError, &appLog)) {
        removeDownloadTemp();
        appendLog(stageError + QLatin1Char('\n'));
        showRunStatus(stageError, false);
        QMessageBox::warning(this, tr("Download"), stageError);
        return;
    }
    const QString tempDir = QDir::toNativeSeparators(downloadTempDir());
    appendLog(tr("Temp directory: %1").arg(tempDir) + QLatin1Char('\n'));
    appendLog(bootLog + QLatin1Char('\n'));
    appendLog(secureLog + QLatin1Char('\n'));
    appendLog(appLog + QLatin1Char('\n'));
    m_process = new QProcess(this);
    m_process->setProcessEnvironment(env);
    m_process->setWorkingDirectory(QFileInfo(script).absolutePath());
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &ProgramDownloadWidget::showProcessOutput);
    const bool chainDa = row->chainDa;
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, chainDa](int code, QProcess::ExitStatus status) {
                QProcess *process = m_process;
                m_process = nullptr;
                if (m_logPoll)
                    m_logPoll->stop();
                pollScriptLog();
                removeDownloadTemp();
                QString message;
                if (m_noDebugProbe)
                    message = tr("No debug probe detected.");
                else if (m_scriptFailed)
                    message = tr("Script failed: %1").arg(m_failStep.isEmpty() ? tr("Download") : m_failStep);
                else if (status == QProcess::CrashExit || code != 0)
                    message = tr("Script finished with code %1").arg(code);
                else
                    message = tr("Script finished.");
                const bool ok = !m_noDebugProbe && !m_scriptFailed && status != QProcess::CrashExit && code == 0;
                if (process)
                    process->deleteLater();
                if (ok && chainDa) {
                    appendLog(tr("Download finished. Starting DA authentication.") + QLatin1Char('\n'));
                    QTimer::singleShot(0, this, [this]() { runDaClose(); });
                    return;
                }
                setDownloadRunning(false);
                appendLog(message + QLatin1Char('\n'));
                showRunStatus(message, ok);
                if (!ok)
                    QMessageBox::warning(this, m_boxTitle, message);
            });
    connect(m_process, &QProcess::errorOccurred, this, [this, script](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_process)
            return;
        QProcess *process = m_process;
        m_process = nullptr;
        process->disconnect(this);
        if (m_logPoll)
            m_logPoll->stop();
        removeDownloadTemp();
        setDownloadRunning(false);
        const QString message = tr("Cannot start script: %1").arg(script);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, m_boxTitle, message);
        process->deleteLater();
    });
    connect(m_process, &QProcess::started, this, [this]() {
        if (!m_process || !m_sendEnter)
            return;
        // 烧录脚本结尾是 pause。先送一个回车，跑完就退出，不用改 bat。
        m_process->write("\r\n");
    });
    m_scriptLogDir = QDir(QFileInfo(script).absolutePath()).filePath(QStringLiteral("log"));
    m_scriptLogFile.clear();
    m_scriptLogOffset = 0;
    m_scriptFailed = false;
    m_noDebugProbe = false;
    m_failStep.clear();
    if (!m_logPoll) {
        m_logPoll = new QTimer(this);
        m_logPoll->setInterval(200);
        connect(m_logPoll, &QTimer::timeout, this, &ProgramDownloadWidget::pollScriptLog);
    }
    m_logPoll->start();
    setDownloadRunning(true);
    appendLog(tr("Script started: %1").arg(QDir::toNativeSeparators(script)) + QLatin1Char('\n'));
    QStringList args;
    args << QStringLiteral("/c") << QDir::toNativeSeparators(script);
    if (!row->scriptArg.isEmpty())
        args << row->scriptArg;
    args << QStringLiteral("--dir") << tempDir;
    m_process->start(QStringLiteral("cmd.exe"), args);
}

void ProgramDownloadWidget::runDaClose()
{
    m_runTitle = tr("DA Authentication");
    m_runStartedMs = QDateTime::currentMSecsSinceEpoch();
    const QString key = resolvedScriptPath(m_key->text());
    if (!QFileInfo::exists(key)) {
        const QString message = tr("Cannot find file: %1").arg(m_key->text());
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        setDownloadRunning(false);
        QMessageBox::warning(this, tr("DA Authentication"), message);
        return;
    }
    const QString obkPath = QDir(QDir::tempPath()).filePath(QStringLiteral("da_close_qt.obk"));
    DaObk::Error obkError = DaObk::Error::Ok;
    const quint32 permission = 0x00005077;
    const QByteArray blob = DaObk::fromPublicKey(key, permission, 1, &obkError);
    if (blob.isEmpty()) {
        QString message;
        if (obkError == DaObk::Error::Read)
            message = tr("Cannot read key: %1").arg(key);
        else if (obkError == DaObk::Error::Pem)
            message = tr("PEM has no Base64: %1").arg(key);
        else
            message = tr("Not a P-256 uncompressed public key");
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        setDownloadRunning(false);
        QMessageBox::warning(this, tr("DA Authentication"), message);
        return;
    }
    QFile obkFile(obkPath);
    if (!obkFile.open(QIODevice::WriteOnly) || obkFile.write(blob) != blob.size()) {
        const QString message = tr("Cannot write OBK: %1").arg(QDir::toNativeSeparators(obkPath));
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        setDownloadRunning(false);
        QMessageBox::warning(this, tr("DA Authentication"), message);
        return;
    }
    obkFile.close();
    appendLog(tr("OBK written: %1 (%2 bytes)").arg(QDir::toNativeSeparators(obkPath)).arg(blob.size())
              + QLatin1Char('\n'));
    runDaScript(QStringLiteral("da/da_close.bat"),
                QStringList() << QDir::toNativeSeparators(key) << QDir::toNativeSeparators(obkPath),
                tr("DA Authentication"));
}

void ProgramDownloadWidget::runErase()
{
    startDaRegression(tr("Erase"));
}

void ProgramDownloadWidget::runDaRegression()
{
    startDaRegression(tr("Run DA Regression"));
}

void ProgramDownloadWidget::startDaRegression(const QString &title)
{
    m_runTitle = title;
    m_runStartedMs = QDateTime::currentMSecsSinceEpoch();
    const QString key = resolvedScriptPath(m_priv->text());
    const QString cert = resolvedScriptPath(m_cert->text());
    QString message;
    if (!QFileInfo::exists(key))
        message = tr("Cannot find file: %1").arg(m_priv->text());
    else if (!QFileInfo::exists(cert))
        message = tr("Cannot find file: %1").arg(m_cert->text());
    if (!message.isEmpty()) {
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, title, message);
        return;
    }
    runDaScript(QStringLiteral("da/da_regression.bat"),
                QStringList() << QDir::toNativeSeparators(key) << QDir::toNativeSeparators(cert),
                title);
}

void ProgramDownloadWidget::runDaScript(const QString &scriptName, const QStringList &scriptArgs,
                                         const QString &title)
{
    if (m_process)
        return;
    m_runTitle = title;
    m_boxTitle = title;
    m_sendEnter = false;
    m_logGlob = QStringLiteral("da_*.log");
    m_runStartedMs = QDateTime::currentMSecsSinceEpoch();
    m_statusLabel->setText(tr("%1 running").arg(m_runTitle));
    m_statusLabel->setStyleSheet(QStringLiteral("QLabel { color: #e65100; }"));
    const QString script = existingFile(acsfParent(), scriptName);
    if (script.isEmpty()) {
        const QString message = tr("Cannot find script: %1").arg(scriptName);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, m_boxTitle, message);
        return;
    }
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString cubeText = m_cubeProg->text().trimmed();
    if (!cubeText.isEmpty()) {
        const QString cli = resolvedScriptPath(cubeText);
        if (!QFileInfo::exists(cli)) {
            const QString message = tr("Cannot find CubeProgrammer: %1").arg(cubeText);
            appendLog(message + QLatin1Char('\n'));
            showRunStatus(message, false);
            QMessageBox::warning(this, m_boxTitle, message);
            return;
        }
        const QString binDir = QDir::toNativeSeparators(QFileInfo(cli).absolutePath());
        env.insert(QStringLiteral("PATH"), binDir + QLatin1Char(';') + env.value(QStringLiteral("PATH")));
    }
    m_process = new QProcess(this);
    m_process->setProcessEnvironment(env);
    m_process->setWorkingDirectory(QFileInfo(script).absolutePath());
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, [this]() {
        if (m_process)
            m_process->readAllStandardOutput();
    });
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int code, QProcess::ExitStatus status) {
                QProcess *process = m_process;
                m_process = nullptr;
                if (m_logPoll)
                    m_logPoll->stop();
                pollScriptLog();
                setDownloadRunning(false);
                QString message;
                if (m_scriptFailed)
                    message = tr("Script failed: %1").arg(m_failStep.isEmpty() ? m_runTitle : m_failStep);
                else if (status == QProcess::CrashExit || code != 0)
                    message = tr("Script finished with code %1").arg(code);
                else
                    message = tr("Script finished.");
                appendLog(message + QLatin1Char('\n'));
                const bool ok = !m_scriptFailed && status != QProcess::CrashExit && code == 0;
                showRunStatus(message, ok);
                if (!ok)
                    QMessageBox::warning(this, m_boxTitle, message);
                if (process)
                    process->deleteLater();
            });
    connect(m_process, &QProcess::errorOccurred, this, [this, script](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_process)
            return;
        QProcess *process = m_process;
        m_process = nullptr;
        process->disconnect(this);
        if (m_logPoll)
            m_logPoll->stop();
        setDownloadRunning(false);
        const QString message = tr("Cannot start script: %1").arg(script);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, m_boxTitle, message);
        process->deleteLater();
    });
    m_scriptLogDir = QDir(QFileInfo(script).absolutePath()).filePath(QStringLiteral("log"));
    m_scriptLogFile.clear();
    m_scriptLogOffset = 0;
    m_scriptFailed = false;
    m_failStep.clear();
    if (!m_logPoll) {
        m_logPoll = new QTimer(this);
        m_logPoll->setInterval(200);
        connect(m_logPoll, &QTimer::timeout, this, &ProgramDownloadWidget::pollScriptLog);
    }
    m_logPoll->start();
    setDownloadRunning(true);
    appendLog(tr("Script started: %1").arg(QDir::toNativeSeparators(script)) + QLatin1Char('\n'));
    QStringList args;
    args << QStringLiteral("/c") << QDir::toNativeSeparators(script);
    args << scriptArgs;
    m_process->start(QStringLiteral("cmd.exe"), args);
}

void ProgramDownloadWidget::chooseImage(QLineEdit *edit, const QString &title,
                                         const QString &filter, const QStringList &suffixes)
{
    const QString path = pickExistingFile(edit, title, filter);
    if (path.isEmpty())
        return;
    const QString suffix = QFileInfo(path).suffix();
    bool allowed = false;
    for (const QString &item : suffixes) {
        if (suffix.compare(item, Qt::CaseInsensitive) == 0) {
            allowed = true;
            break;
        }
    }
    if (!allowed) {
        QString message = tr("Boot program must be a HEX file: %1").arg(path);
        if (suffixes.contains(QStringLiteral("fwmp")))
            message = tr("Select a BIN or FWMP file: %1").arg(path);
        else if (suffixes.contains(QStringLiteral("pem")))
            message = tr("Select a PEM public key: %1").arg(path);
        else if (suffixes.contains(QStringLiteral("bat")))
            message = tr("Select a BAT script: %1").arg(path);
        else if (suffixes.contains(QStringLiteral("b64")))
            message = tr("Select a B64 certificate chain: %1").arg(path);
        QMessageBox::warning(this, title, message);
        return;
    }
    showPath(edit, path);
    saveSettings();
}

void ProgramDownloadWidget::showStoredOrDefault(QLineEdit *edit, const QString &saved,
                                                 const QString &relativeToAcsf)
{
    if (!saved.isEmpty()) {
        const QString resolved = resolvedScriptPath(saved);
        if (QFileInfo::exists(resolved)) {
            showPath(edit, resolved);
            return;
        }
    }
    const QString full = existingFile(acsfParent(), relativeToAcsf);
    if (!full.isEmpty())
        showPath(edit, full);
    else
        edit->setText(QDir::toNativeSeparators(relativeToAcsf));
}

void ProgramDownloadWidget::chooseCubeProg()
{
    const QString path = pickExistingFile(
        m_cubeProg, tr("Change Path"),
        tr("STM32_Programmer_CLI (STM32_Programmer_CLI.exe);;All Files (*)"));
    if (path.isEmpty())
        return;
    showPath(m_cubeProg, path);
    saveSettings();
}

void ProgramDownloadWidget::useDefaultCube()
{
    const QString installed = defaultCubeProg();
    if (installed.isEmpty())
        m_cubeProg->clear();
    else
        showPath(m_cubeProg, installed);
    saveSettings();
}

void ProgramDownloadWidget::generateDaObk()
{
    const QString key = daFile(QStringLiteral("ROT_Provisioning/DA/Keys/key_1_root_pub.pem"));
    const QString out = daFile(QStringLiteral("ROT_Provisioning/DA/Binary/DA_Config.obk"));
    DaObkDialog dialog(key, out, this);
    dialog.exec();
}

void ProgramDownloadWidget::inspectPackage()
{
    if (!m_inspectDialog)
        m_inspectDialog = new PackageInspectDialog(this);
    if (m_inspectDialog->isMinimized())
        m_inspectDialog->showNormal();
    else
        m_inspectDialog->show();
    m_inspectDialog->raise();
    m_inspectDialog->activateWindow();
}

void ProgramDownloadWidget::restoreFirmware()
{
    if (!m_restoreDialog)
        m_restoreDialog = new FirmwareRestoreDialog(this);
    if (m_restoreDialog->isMinimized())
        m_restoreDialog->showNormal();
    else
        m_restoreDialog->show();
    m_restoreDialog->raise();
    m_restoreDialog->activateWindow();
}

void ProgramDownloadWidget::signAndPack()
{
    if (!m_signPackDialog) {
        m_signPackDialog = new SignPackDialog(this);
        connect(m_signPackDialog, &SignPackDialog::signingChanged, this, [this](bool running) {
            if (running)
                setDownloadRunning(true);
            else if (!m_process)
                setDownloadRunning(false);
        });
    }
    m_signPackDialog->setDownloadBusy(m_process != nullptr);
    if (m_signPackDialog->isMinimized())
        m_signPackDialog->showNormal();
    else
        m_signPackDialog->show();
    m_signPackDialog->raise();
    m_signPackDialog->activateWindow();
}

void ProgramDownloadWidget::createGd32Mbl()
{
    if (!m_gd32MblDialog) {
        m_gd32MblDialog = new Gd32MblPackDialog(this);
        connect(m_gd32MblDialog, &Gd32MblPackDialog::packingChanged, this, [this](bool running) {
            if (running)
                setDownloadRunning(true);
            else if (!m_process)
                setDownloadRunning(false);
        });
    }
    m_gd32MblDialog->setDownloadBusy(m_process != nullptr);
    if (m_gd32MblDialog->isMinimized())
        m_gd32MblDialog->showNormal();
    else
        m_gd32MblDialog->show();
    m_gd32MblDialog->raise();
    m_gd32MblDialog->activateWindow();
}

void ProgramDownloadWidget::signPackCompress()
{
    if (!m_compressDialog) {
        m_compressDialog = new FwmpCompressDialog(this);
        connect(m_compressDialog, &FwmpCompressDialog::signingChanged, this, [this](bool running) {
            if (running)
                setDownloadRunning(true);
            else if (!m_process)
                setDownloadRunning(false);
        });
    }
    m_compressDialog->setDownloadBusy(m_process != nullptr);
    if (m_compressDialog->isMinimized())
        m_compressDialog->showNormal();
    else
        m_compressDialog->show();
    m_compressDialog->raise();
    m_compressDialog->activateWindow();
}

void ProgramDownloadWidget::runChipReset()
{
    if (m_process)
        return;
    const QString typed = m_cubeProg->text().trimmed();
    const QString cli = typed.isEmpty() ? defaultCubeProg() : resolvedScriptPath(typed);
    if (cli.isEmpty() || !QFileInfo::exists(cli)) {
        const QString message = tr("Cannot find CubeProgrammer: %1").arg(
            typed.isEmpty() ? tr("Default programmer search") : typed);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, tr("Chip reset"), message);
        return;
    }
    m_chipResetCli = cli;
    m_chipResetStep = 0;
    m_chipResetFailed = false;
    m_noDebugProbe = false;
    m_scriptLogFile.clear();
    if (m_logPoll)
        m_logPoll->stop();
    m_runTitle = tr("Chip reset");
    m_boxTitle = m_runTitle;
    m_runStartedMs = QDateTime::currentMSecsSinceEpoch();
    m_statusLabel->setText(m_runTitle);
    m_statusLabel->setStyleSheet(QStringLiteral("QLabel { color: #e65100; }"));
    setDownloadRunning(true);
    startChipResetStep();
}

void ProgramDownloadWidget::startChipResetStep()
{
    const QString command = m_chipResetStep == 0
        ? QStringLiteral("-c port=SWD speed=fast ap=1 mode=Hotplug -rst")
        : QStringLiteral("-c port=SWD speed=fast ap=1 mode=Hotplug -hardRst");
    appendLog((m_chipResetStep == 0 ? tr("Software reset") : tr("Hardware reset")) + QLatin1Char('\n'));
    appendLog(QDir::toNativeSeparators(m_chipResetCli) + QLatin1Char(' ') + command + QLatin1Char('\n'));
    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &ProgramDownloadWidget::showProcessOutput);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int code, QProcess::ExitStatus status) {
                showProcessOutput();
                if (status == QProcess::CrashExit || code != 0 || m_noDebugProbe)
                    m_chipResetFailed = true;
                QProcess *process = m_process;
                m_process = nullptr;
                if (process)
                    process->deleteLater();
                if (m_chipResetStep == 0) {
                    m_chipResetStep = 1;
                    startChipResetStep();
                    return;
                }
                setDownloadRunning(false);
                const QString message = m_noDebugProbe
                    ? tr("No debug probe detected.")
                    : (m_chipResetFailed ? tr("Chip reset failed.") : tr("Chip reset finished."));
                appendLog(message + QLatin1Char('\n'));
                showRunStatus(message, !m_chipResetFailed);
                if (m_chipResetFailed)
                    QMessageBox::warning(this, m_boxTitle, message);
            });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_process)
            return;
        QProcess *process = m_process;
        m_process = nullptr;
        process->disconnect(this);
        process->deleteLater();
        setDownloadRunning(false);
        const QString message = tr("Cannot start script: %1").arg(m_chipResetCli);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, m_boxTitle, message);
    });
    m_process->start(m_chipResetCli, command.split(QLatin1Char(' '), QString::SkipEmptyParts));
}

void ProgramDownloadWidget::runH5f4Factory()
{
    runFactoryReset(tr("H5F4 factory settings"), QStringLiteral("STM32H5F4_Reset.bat"));
}

void ProgramDownloadWidget::runH573Factory()
{
    runFactoryReset(tr("H573 factory settings"), QStringLiteral("STM32H573_Reset.bat"));
}

void ProgramDownloadWidget::runFactoryReset(const QString &title, const QString &scriptName)
{
    if (m_process)
        return;
    const bool h5f4 = scriptName == QLatin1String("STM32H5F4_Reset.bat");
    const QString hintKey = h5f4 ? QStringLiteral("hideH5f4FactoryResetHint")
                                 : QStringLiteral("hideFactoryResetHint");
    QString hint = tr("Connect the chip and debugger reset lines before reset.").toHtmlEscaped();
    if (h5f4) {
        hint += QLatin1String("<br><span style=\"color:#ff0000; font-weight:700;\">")
            + tr("Power cycle is required.").toHtmlEscaped()
            + QLatin1String("</span>");
    }
    QSettings settings;
    settings.beginGroup(QStringLiteral("ProgramDownload"));
    if (!settings.value(hintKey).toBool()) {
        QMessageBox box(QMessageBox::Information, title, hint,
                        QMessageBox::Ok | QMessageBox::Cancel, this);
        if (h5f4)
            box.setTextFormat(Qt::RichText);
        box.setDefaultButton(QMessageBox::Cancel);
        if (QAbstractButton *ok = box.button(QMessageBox::Ok))
            ok->setText(tr("OK"));
        if (QAbstractButton *cancel = box.button(QMessageBox::Cancel))
            cancel->setText(tr("Cancel"));
        auto *again = new QCheckBox(tr("Do not show this again."), &box);
        box.setCheckBox(again);
        const int choice = box.exec();
        if (again->isChecked())
            settings.setValue(hintKey, true);
        if (choice != QMessageBox::Ok)
            return;
    }
    const QString script = factoryResetScript(scriptName);
    if (script.isEmpty()) {
        const QString message = tr("Cannot find script: %1").arg(scriptName);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, title, message);
        return;
    }
    m_factoryScript = script;
    m_factoryCli.clear();
    const QString cubeText = m_cubeProg->text().trimmed();
    if (!cubeText.isEmpty()) {
        const QString cli = resolvedScriptPath(cubeText);
        if (!QFileInfo::exists(cli)) {
            const QString message = tr("Cannot find CubeProgrammer: %1").arg(cubeText);
            appendLog(message + QLatin1Char('\n'));
            showRunStatus(message, false);
            QMessageBox::warning(this, title, message);
            return;
        }
        m_factoryCli = cli;
    }
    m_factoryRun = 0;
    m_factoryPasses = 2;
    m_runTitle = title;
    m_boxTitle = m_runTitle;
    m_runStartedMs = QDateTime::currentMSecsSinceEpoch();
    m_scriptFailed = false;
    m_failStep.clear();
    m_factoryFailed = false;
    m_scriptLogFile.clear();
    if (m_logPoll)
        m_logPoll->stop();
    startFactoryPass();
}

void ProgramDownloadWidget::startFactoryPass()
{
    if (m_process || m_factoryScript.isEmpty())
        return;
    ++m_factoryRun;
    m_sendEnter = true;
    m_statusLabel->setText(tr("%1 running").arg(m_runTitle));
    m_statusLabel->setStyleSheet(QStringLiteral("QLabel { color: #e65100; }"));
    appendLog(tr("%1 pass %2 of %3").arg(m_runTitle).arg(m_factoryRun).arg(m_factoryPasses) + QLatin1Char('\n'));
    appendLog(tr("Script started: %1").arg(QDir::toNativeSeparators(m_factoryScript)) + QLatin1Char('\n'));

    m_process = new QProcess(this);
    m_process->setWorkingDirectory(QFileInfo(m_factoryScript).absolutePath());
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &ProgramDownloadWidget::showProcessOutput);
    connect(m_process, &QProcess::started, this, [this]() {
        if (!m_process || !m_sendEnter)
            return;
        m_process->write("\r\n");
    });
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int code, QProcess::ExitStatus status) {
                QProcess *process = m_process;
                m_process = nullptr;
                const bool passOk = !m_scriptFailed && status != QProcess::CrashExit && code == 0;
                const QString message = passOk
                    ? tr("Script finished.")
                    : tr("Script finished with code %1").arg(code);
                appendLog(message + QLatin1Char('\n'));
                if (!passOk)
                    m_factoryFailed = true;
                if (process)
                    process->deleteLater();
                if (m_factoryRun < m_factoryPasses) {
                    m_scriptFailed = false;
                    m_failStep.clear();
                    startFactoryPass();
                    return;
                }
                setDownloadRunning(false);
                const QString done = m_factoryFailed ? tr("Script failed: %1").arg(m_runTitle) : tr("Script finished.");
                showRunStatus(done, !m_factoryFailed);
                if (m_factoryFailed)
                    QMessageBox::warning(this, m_boxTitle, done);
            });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_process)
            return;
        QProcess *process = m_process;
        m_process = nullptr;
        process->disconnect(this);
        setDownloadRunning(false);
        const QString message = tr("Cannot start script: %1").arg(m_factoryScript);
        appendLog(message + QLatin1Char('\n'));
        showRunStatus(message, false);
        QMessageBox::warning(this, m_boxTitle, message);
        process->deleteLater();
    });
    setDownloadRunning(true);
    QStringList args;
    args << QStringLiteral("/c") << QDir::toNativeSeparators(m_factoryScript);
    if (!m_factoryCli.isEmpty())
        args << QDir::toNativeSeparators(m_factoryCli);
    m_process->start(QStringLiteral("cmd.exe"), args);
}

void ProgramDownloadWidget::loadSettings()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("ProgramDownload"));
    const QString saved = settings.value(QStringLiteral("cubeProgPath")).toString();
    if (!saved.isEmpty())
        showPath(m_cubeProg, saved);
    else {
        const QString installed = defaultCubeProg();
        if (!installed.isEmpty())
            showPath(m_cubeProg, installed);
    }
    eachRow([&](ImageRow *row) {
        showStoredOrDefault(row->boot, settings.value(row->bootKey).toString(), row->defaultBoot);
        showStoredOrDefault(row->secure, settings.value(row->secureKey).toString(), row->defaultSecure);
        QString savedApp = settings.value(row->appKey).toString();
        const QString oldHex = QString(row->defaultApp).replace(QLatin1String(".bin"), QLatin1String(".hex"));
        if (QDir::fromNativeSeparators(savedApp).endsWith(oldHex))
            savedApp.clear();
        showStoredOrDefault(row->app, savedApp, row->defaultApp);
    });
    const QString savedKey = settings.value(QStringLiteral("g0ReleaseKey")).toString();
    if (!savedKey.isEmpty())
        showPath(m_key, savedKey);
    else
        showPath(m_key, factoryDaFile(QStringLiteral("da-root-ca.pub.pem")));
    const bool leaf = settings.value(QStringLiteral("g0DaLevel"), QStringLiteral("leaf")).toString()
            != QLatin1String("intermediate");
    m_leaf->blockSignals(true);
    m_intermediate->blockSignals(true);
    m_leaf->setChecked(leaf);
    m_intermediate->setChecked(!leaf);
    m_leaf->blockSignals(false);
    m_intermediate->blockSignals(false);
    const QString savedPriv = settings.value(QStringLiteral("g0DaPriv")).toString();
    const QString savedCert = settings.value(QStringLiteral("g0DaCert")).toString();
    if (!savedPriv.isEmpty() && !savedCert.isEmpty()) {
        showPath(m_priv, savedPriv);
        showPath(m_cert, savedCert);
    } else {
        showDaMaterial(leaf);
    }
    const QString filter = settings.value(QStringLiteral("productFilter"), QStringLiteral("all")).toString();
    int filterIndex = m_productFilter->count() - 1;
    if (filter != QLatin1String("all")) {
        for (int i = 0; i < kProductCount; ++i) {
            if (m_products[i].name == filter) {
                filterIndex = i;
                break;
            }
        }
    }
    m_productFilter->blockSignals(true);
    m_productFilter->setCurrentIndex(filterIndex);
    m_productFilter->blockSignals(false);
    applyProductFilter();
    const bool extend = settings.value(QStringLiteral("featureExtend"), false).toBool();
    m_featureExtend->blockSignals(true);
    m_featureExtend->setChecked(extend);
    m_featureExtend->blockSignals(false);
    applyFeatureExtend(extend);
    settings.endGroup();
    saveSettings();
}

void ProgramDownloadWidget::saveSettings() const
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("ProgramDownload"));
    settings.setValue(QStringLiteral("cubeProgPath"), storedScriptPath(m_cubeProg->text()));
    for (const ProductPane &pane : m_products) {
        const ImageRow *rows[] = {&pane.test, &pane.debug, &pane.release};
        for (const ImageRow *row : rows) {
            settings.setValue(row->bootKey, storedScriptPath(row->boot->text()));
            settings.setValue(row->secureKey, storedScriptPath(row->secure->text()));
            settings.setValue(row->appKey, storedScriptPath(row->app->text()));
        }
    }
    settings.setValue(QStringLiteral("g0ReleaseKey"), storedScriptPath(m_key->text()));
    settings.setValue(QStringLiteral("g0DaLevel"),
                      m_leaf->isChecked() ? QStringLiteral("leaf") : QStringLiteral("intermediate"));
    settings.setValue(QStringLiteral("g0DaPriv"), storedScriptPath(m_priv->text()));
    settings.setValue(QStringLiteral("g0DaCert"), storedScriptPath(m_cert->text()));
    QString filter = QStringLiteral("all");
    const int filterIndex = m_productFilter->currentIndex();
    if (filterIndex >= 0 && filterIndex < kProductCount)
        filter = m_products[filterIndex].name;
    settings.setValue(QStringLiteral("productFilter"), filter);
    settings.setValue(QStringLiteral("featureExtend"), m_featureExtend->isChecked());
    settings.endGroup();
}

void ProgramDownloadWidget::retranslateUi()
{
    m_cubeLabel->setText(tr("STM32CubeProgrammer:"));
    m_cubeProg->setPlaceholderText(tr("Default programmer search"));
    m_changeCube->setText(tr("Change Path"));
    m_defaultCube->setText(tr("Use Default"));
    m_genObk->setText(tr("Generate DA OBK"));
    m_inspectPackage->setText(tr("Inspect signature package"));
    m_restoreFirmware->setText(tr("Restore firmware"));
    m_signPack->setText(tr("Sign and pack"));
    m_gd32Mbl->setText(tr("Create GD32H737 MBL"));
    m_signPackZip->setText(tr("Sign, pack and compress"));
    m_chipReset->setText(tr("Chip reset"));
    m_h573Factory->setText(tr("H573 factory settings"));
    m_h5f4Factory->setText(tr("H5F4 factory settings"));
    m_productLabel->setText(tr("Product selection:"));
    m_featureExtend->setText(tr("Feature extension"));
    const int filter = m_productFilter->currentIndex();
    m_productFilter->blockSignals(true);
    m_productFilter->clear();
    for (const ProductPane &pane : m_products)
        m_productFilter->addItem(pane.name);
    m_productFilter->addItem(tr("Show all"));
    const int last = m_productFilter->count() - 1;
    m_productFilter->setCurrentIndex(filter >= 0 && filter <= last ? filter : last);
    m_productFilter->blockSignals(false);
    for (ProductPane &pane : m_products) {
        pane.header->setProperty("drawerTitle", pane.name);
        pane.test.title->setText(tr("%1 test program:").arg(pane.name));
        pane.debug.title->setText(tr("%1 debug program:").arg(pane.name));
        pane.release.title->setText(tr("%1 release program:").arg(pane.name));
        pane.test.download->setToolTip(tr("This program can be debugged. The test program opens the serial port on both the secure and non-secure sides and shows the test run. Note: ITS and PS are erased."));
        pane.debug.download->setToolTip(tr("This program turns debug on and turns off non-secure side tests."));
        pane.release.download->setToolTip(tr("This program turns debug off and turns DA authentication on. Erase the program before programming again."));
    }
    m_daTitle->setText(tr("DA"));
    m_erase->setText(tr("Erase"));
    m_eraseHint->setText(tr("Connect the reset line before erase."));
    refreshDrawers();
    m_clearLog->setText(tr("Clear Log"));
    m_log->setPlaceholderText(tr("Script output"));
    eachRow([this](ImageRow *row) {
        row->bootLabel->setText(tr("Boot program:"));
        row->secureLabel->setText(tr("Secure program:"));
        row->appLabel->setText(tr("Application:"));
        row->chooseBoot->setText(tr("Select Boot"));
        row->chooseBoot->setToolTip(tr("Select a .hex file only.\nIt is copied as bl2.hex when downloading. The script programs this hex, and the addresses are inside the file."));
        row->chooseSecure->setText(tr("Select Secure Program"));
        row->chooseSecure->setToolTip(tr("Select a .bin or a packed .fwmp file.\nA .bin file must be 512 KB.\nA .fwmp file is the packed firmware and must be 524352 bytes (512 KB plus a 64-byte header). It is unpacked when downloading."));
        row->chooseApp->setText(tr("Select Application"));
        row->chooseApp->setToolTip(tr("Select a .bin or a packed .fwmp file.\nA .bin file must be 1 MB.\nA .fwmp file is the packed firmware and must be 1048640 bytes (1 MB plus a 64-byte header). It is unpacked when downloading."));
        row->download->setText(tr("Download Program"));
    });
    m_keyLabel->setText(tr("Public key:"));
    m_chooseKey->setText(tr("Select Public Key"));
    m_chooseKey->setToolTip(tr("Select a PEM public key (.pem). It is used to generate the DA OBK."));
    m_daClose->setText(tr("DA Authentication"));
    m_daClose->setToolTip(tr("Generate an OBK from this public key, write it, and set the product state to CLOSED. If the chip is already PROVISIONING, finish that close."));
    m_leaf->setText(tr("Leaf"));
    m_intermediate->setText(tr("Intermediate"));
    m_privLabel->setText(tr("Private key:"));
    m_choosePriv->setText(tr("Select Private Key"));
    m_certLabel->setText(tr("Certificate chain:"));
    m_chooseCert->setText(tr("Select Certificate Chain"));
    m_chooseCert->setToolTip(tr("Select a certificate chain file (.b64). The private key must match the last certificate."));
    m_regress->setText(tr("Run DA Regression"));
    m_regress->setToolTip(tr("Full regression back to Open. If the chip is PROVISIONING and the certificate regression fails, recover with the password OBK."));
}

void ProgramDownloadWidget::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}
