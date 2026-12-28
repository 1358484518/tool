#include "Gd32MblPackDialog.h"

#include "FwmpSign.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QButtonGroup>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTextCursor>
#include <QVBoxLayout>

namespace {

/** 输出目录里这次会写出的四个文件。主文件名由用户决定。 */
QStringList outputPaths(const QString &directory, const QString &fileName)
{
    const QDir dir(directory);
    return QStringList()
        << dir.filePath(fileName)
        << dir.filePath(QStringLiteral("imagePublicKey.bin"))
        << dir.filePath(QStringLiteral("imagePublicKeyMDT.bin"))
        << dir.filePath(QStringLiteral("imagePublicKeyMD.bin"));
}

/** 文件名不能带路径，也不能和三份配套公钥文件重名。 */
bool fileNameOk(const QString &name, QString *error)
{
    if (name.isEmpty()) {
        *error = QObject::tr("Enter an output file name.");
        return false;
    }
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
        || name == QLatin1String(".") || name == QLatin1String("..")) {
        *error = QObject::tr("Output file name cannot contain a path.");
        return false;
    }
    const QString reserved[] = {
        QStringLiteral("imagePublicKey.bin"),
        QStringLiteral("imagePublicKeyMDT.bin"),
        QStringLiteral("imagePublicKeyMD.bin"),
    };
    for (const QString &item : reserved) {
        if (name.compare(item, Qt::CaseInsensitive) == 0) {
            *error = QObject::tr("Output file name cannot match a companion key file.");
            return false;
        }
    }
    return true;
}

} // namespace

Gd32MblPackDialog::Gd32MblPackDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowFlags(Qt::Window
                   | Qt::WindowTitleHint
                   | Qt::WindowSystemMenuHint
                   | Qt::WindowMinimizeButtonHint
                   | Qt::WindowMaximizeButtonHint
                   | Qt::WindowCloseButtonHint);
    resize(760, 480);
    auto *layout = new QVBoxLayout(this);

    auto addPathRow = [this, layout](QLabel **label, QLineEdit **edit, QPushButton **browse) {
        auto *row = new QHBoxLayout();
        *label = new QLabel(this);
        *edit = new QLineEdit(this);
        *browse = new QPushButton(this);
        row->addWidget(*label);
        row->addWidget(*edit, 1);
        row->addWidget(*browse);
        layout->addLayout(row);
    };
    addPathRow(&m_bootLabel, &m_boot, &m_bootBrowse);
    addPathRow(&m_dirLabel, &m_directory, &m_dirBrowse);

    auto *nameRow = new QHBoxLayout();
    m_nameLabel = new QLabel(this);
    m_fileName = new QLineEdit(this);
    nameRow->addWidget(m_nameLabel);
    nameRow->addWidget(m_fileName, 1);
    layout->addLayout(nameRow);

    auto *modeRow = new QHBoxLayout();
    m_dev = new QRadioButton(this);
    m_remote = new QRadioButton(this);
    auto *modeGroup = new QButtonGroup(this);
    modeGroup->addButton(m_dev);
    modeGroup->addButton(m_remote);
    m_remote->setChecked(true);  // 默认远程正式签名
    modeRow->addWidget(m_dev);
    modeRow->addWidget(m_remote);
    modeRow->addStretch();
    layout->addLayout(modeRow);

    m_create = new QPushButton(this);
    layout->addWidget(m_create, 0, Qt::AlignLeft);

    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(2000);
    layout->addWidget(m_log, 1);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    connect(m_bootBrowse, &QPushButton::clicked, this, &Gd32MblPackDialog::chooseBoot);
    connect(m_dirBrowse, &QPushButton::clicked, this, &Gd32MblPackDialog::chooseDirectory);
    connect(m_create, &QPushButton::clicked, this, &Gd32MblPackDialog::startPack);
    connect(m_boot, &QLineEdit::editingFinished, this, &Gd32MblPackDialog::saveSettings);
    connect(m_directory, &QLineEdit::editingFinished, this, &Gd32MblPackDialog::saveSettings);
    connect(m_fileName, &QLineEdit::editingFinished, this, &Gd32MblPackDialog::saveSettings);
    connect(m_dev, &QRadioButton::toggled, this, &Gd32MblPackDialog::saveSettings);
    connect(m_remote, &QRadioButton::toggled, this, &Gd32MblPackDialog::saveSettings);

    loadSettings();
    retranslateUi();
    updateButtons();
}

Gd32MblPackDialog::~Gd32MblPackDialog()
{
    saveSettings();
    if (m_process) {
        m_process->blockSignals(true);
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

void Gd32MblPackDialog::setDownloadBusy(bool busy)
{
    m_downloadBusy = busy;
    updateButtons();
}

void Gd32MblPackDialog::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QDialog::changeEvent(event);
}

void Gd32MblPackDialog::closeEvent(QCloseEvent *event)
{
    saveSettings();
    QDialog::closeEvent(event);
}

void Gd32MblPackDialog::retranslateUi()
{
    setWindowTitle(tr("Create GD32H737 MBL"));
    m_bootLabel->setText(tr("Boot file:"));
    m_bootBrowse->setText(tr("Select path"));
    m_dirLabel->setText(tr("Output directory:"));
    m_dirBrowse->setText(tr("Select path"));
    m_nameLabel->setText(tr("File name:"));
    m_dev->setText(tr("Development sign"));
    m_remote->setText(tr("Remote sign"));
    m_create->setText(tr("Create GD32H737 MBL"));
}

void Gd32MblPackDialog::loadSettings()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("ProgramDownload"));
    m_boot->setText(settings.value(QStringLiteral("gd32MblBoot")).toString());
    m_directory->setText(settings.value(QStringLiteral("gd32MblOutDir")).toString());
    m_fileName->setText(settings.value(QStringLiteral("gd32MblOutName")).toString());
    const bool remote = settings.value(QStringLiteral("gd32MblRemote"), true).toBool();
    settings.endGroup();
    if (m_fileName->text().trimmed().isEmpty())
        m_fileName->setText(QStringLiteral("SecImage.bin"));
    m_remote->setChecked(remote);
    m_dev->setChecked(!remote);
}

void Gd32MblPackDialog::saveSettings() const
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("ProgramDownload"));
    settings.setValue(QStringLiteral("gd32MblBoot"), m_boot->text().trimmed());
    settings.setValue(QStringLiteral("gd32MblOutDir"), m_directory->text().trimmed());
    settings.setValue(QStringLiteral("gd32MblOutName"), m_fileName->text().trimmed());
    settings.setValue(QStringLiteral("gd32MblRemote"), m_remote->isChecked());
    settings.endGroup();
}

void Gd32MblPackDialog::updateButtons()
{
    const bool enabled = !m_busy && !m_downloadBusy;
    m_create->setEnabled(enabled);
    m_bootBrowse->setEnabled(enabled);
    m_dirBrowse->setEnabled(enabled);
    m_dev->setEnabled(enabled);
    m_remote->setEnabled(enabled);
}

void Gd32MblPackDialog::chooseBoot()
{
    const QString start = m_boot->text().trimmed().isEmpty()
        ? QCoreApplication::applicationDirPath()
        : QFileInfo(m_boot->text().trimmed()).absolutePath();
    const QString file = QFileDialog::getOpenFileName(
        this, tr("Create GD32H737 MBL"), start,
        tr("BIN Files (*.bin);;All Files (*)"));
    if (file.isEmpty())
        return;
    m_boot->setText(QDir::toNativeSeparators(file));
    if (m_directory->text().trimmed().isEmpty())
        m_directory->setText(QDir::toNativeSeparators(QFileInfo(file).absolutePath()));
    saveSettings();
}

void Gd32MblPackDialog::chooseDirectory()
{
    const QString start = m_directory->text().trimmed().isEmpty()
        ? QCoreApplication::applicationDirPath()
        : m_directory->text().trimmed();
    const QString path = QFileDialog::getExistingDirectory(this, tr("Output directory"), start);
    if (path.isEmpty())
        return;
    m_directory->setText(QDir::toNativeSeparators(path));
    saveSettings();
}

QString Gd32MblPackDialog::outputName() const
{
    QString name = m_fileName->text().trimmed();
    if (name.isEmpty())
        name = QStringLiteral("SecImage.bin");
    if (!name.endsWith(QLatin1String(".bin"), Qt::CaseInsensitive))
        name += QStringLiteral(".bin");
    return name;
}

QString Gd32MblPackDialog::packPython(const QString &kit) const
{
    const QStringList candidates = {
        QDir(kit).filePath(QStringLiteral(".venv/Scripts/python.exe")),
        QDir(kit).filePath(QStringLiteral(".venv/bin/python.exe")),
        QStandardPaths::findExecutable(QStringLiteral("python")),
        QStandardPaths::findExecutable(QStringLiteral("python3")),
    };
    for (const QString &path : candidates) {
        if (!path.isEmpty() && QFileInfo::exists(path))
            return path;
    }
    return QString();
}

bool Gd32MblPackDialog::askDevPassword(QString *password)
{
    bool ok = false;
    const QString typed = QInputDialog::getText(
        this, tr("Create GD32H737 MBL"), tr("Development pack password:"),
        QLineEdit::Password, QString(), &ok);
    if (!ok)
        return false;
    *password = typed;
    return true;
}

bool Gd32MblPackDialog::confirmOverwrite(const QStringList &paths)
{
    QStringList existing;
    for (const QString &path : paths) {
        if (QFileInfo::exists(path))
            existing << QDir::toNativeSeparators(path);
    }
    if (existing.isEmpty())
        return true;
    return QMessageBox::question(
               this, tr("Create GD32H737 MBL"),
               tr("These files already exist. Overwrite?\n%1").arg(existing.join(QLatin1Char('\n'))))
        == QMessageBox::Yes;
}

void Gd32MblPackDialog::startPack()
{
    if (m_busy || m_downloadBusy)
        return;

    const QString boot = m_boot->text().trimmed();
    const QString directory = m_directory->text().trimmed();
    const QString fileName = outputName();
    QString error;
    if (boot.isEmpty() || !QFileInfo::exists(boot)) {
        fail(tr("Select a boot file."));
        return;
    }
    if (QFileInfo(boot).fileName().compare(QLatin1String("jump_boot.bin"), Qt::CaseInsensitive) == 0) {
        fail(tr("Do not pack jump_boot.bin. Select the MBL boot.bin."));
        return;
    }
    if (directory.isEmpty()) {
        fail(tr("Select an output path."));
        return;
    }
    if (!fileNameOk(fileName, &error)) {
        fail(error);
        return;
    }

    QString devPassword;
    if (m_dev->isChecked()) {
        // 开发封装先核对口令。取消或空都不继续，口令不写进日志
        if (!askDevPassword(&devPassword) || devPassword.isEmpty()) {
            fail(tr("Development pack password is required."));
            return;
        }
    }

    const QString kit = fwmpSignKit();
    const QString script = QDir(kit).filePath(QStringLiteral("pack_secimage.py"));
    if (kit.isEmpty() || !QFileInfo::exists(script)) {
        fail(tr("Cannot find pack script: %1").arg(QStringLiteral("sign_kit/pack_secimage.py")));
        return;
    }
    const QString python = packPython(kit);
    if (python.isEmpty()) {
        fail(tr("Cannot find Python to run pack_secimage.py."));
        return;
    }

    QDir().mkpath(directory);
    const QStringList outputs = outputPaths(directory, fileName);
    if (!confirmOverwrite(outputs))
        return;

    m_fileName->setText(fileName);
    saveSettings();
    m_expected = outputs.first();
    m_log->clear();
    m_status->clear();

    QStringList args;
    args << QDir::toNativeSeparators(script)
         << QDir::toNativeSeparators(boot)
         << QStringLiteral("--out-dir")
         << QDir::toNativeSeparators(directory)
         << QStringLiteral("--out-name")
         << fileName
         << QStringLiteral("--sign-kit")
         << QDir::toNativeSeparators(kit)
         << QStringLiteral("--key-id")
         << QStringLiteral("RD0047-GD")
         << (m_dev->isChecked() ? QStringLiteral("--dev") : QStringLiteral("--prod"));
    if (m_dev->isChecked()) {
        args << QStringLiteral("--password") << devPassword;
    }

    QStringList shown = args;
    const int passwordAt = shown.indexOf(QStringLiteral("--password"));
    if (passwordAt >= 0 && passwordAt + 1 < shown.size())
        shown[passwordAt + 1] = QStringLiteral("******");  // 日志里不写开发口令

    log(tr("Sign kit: %1").arg(QDir::toNativeSeparators(kit)) + QLatin1Char('\n'));
    log(QDir::toNativeSeparators(python) + QLatin1Char(' ') + shown.join(QLatin1Char(' ')) + QLatin1Char('\n'));

    m_process = new QProcess(this);
    m_process->setWorkingDirectory(kit);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, [this]() {
        if (!m_process)
            return;
        const QString text = QString::fromLocal8Bit(m_process->readAllStandardOutput());
        if (!text.isEmpty())
            log(text);
    });
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int code, QProcess::ExitStatus) {
                if (!m_process)
                    return;
                const QString tail = QString::fromLocal8Bit(m_process->readAllStandardOutput());
                if (!tail.isEmpty())
                    log(tail);
                QProcess *process = m_process;
                m_process = nullptr;
                process->deleteLater();
                onPackFinished(code);
            });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_process)
            return;
        QProcess *process = m_process;
        m_process = nullptr;
        process->deleteLater();
        m_busy = false;
        updateButtons();
        emit packingChanged(false);
        fail(tr("Cannot start script: %1").arg(QStringLiteral("pack_secimage.py")));
    });

    m_busy = true;
    updateButtons();
    emit packingChanged(true);
    m_process->start(python, args);
}

void Gd32MblPackDialog::onPackFinished(int code)
{
    m_busy = false;
    updateButtons();
    emit packingChanged(false);

    const QString directory = m_directory->text().trimmed();
    const QStringList outputs = outputPaths(directory, outputName());
    bool allExist = true;
    for (const QString &path : outputs) {
        if (!QFileInfo::exists(path))
            allExist = false;
    }
    if (code == 0 && allExist) {
        succeed(tr("Wrote %1").arg(QDir::toNativeSeparators(m_expected)));
        return;
    }
    fail(tr("MBL pack failed, exit code %1").arg(code));
}

void Gd32MblPackDialog::fail(const QString &message)
{
    log(message + QLatin1Char('\n'));
    m_status->setText(message);
    QMessageBox::warning(this, tr("Create GD32H737 MBL"), message);
}

void Gd32MblPackDialog::succeed(const QString &message)
{
    log(message + QLatin1Char('\n'));
    m_status->setText(message);
}

void Gd32MblPackDialog::log(const QString &text)
{
    m_log->moveCursor(QTextCursor::End);
    m_log->insertPlainText(text);
    m_log->moveCursor(QTextCursor::End);
}
