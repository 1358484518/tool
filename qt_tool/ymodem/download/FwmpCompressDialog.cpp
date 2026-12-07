#include "FwmpCompressDialog.h"

#include "FwmpSign.h"
#include "FwmpV1.h"
#include "FwmpV2.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QVBoxLayout>

namespace {

/** 四个槽位的名字、板、侧和固定长度。 */
struct SlotDef
{
    const char *name;
    bool secc;
    bool secure;
    int size;
};

const SlotDef kSlots[] = {
    {"SECC_S", true, true, 524288},
    {"SECC_NS", true, false, 1048576},
    {"CCU_S", false, true, 524288},
    {"CCU_NS", false, false, 1048576},
};

/** 两个路径在 Windows 上忽略大小写视为同一个文件。 */
bool samePath(const QString &left, const QString &right)
{
    return QFileInfo(left).absoluteFilePath().compare(QFileInfo(right).absoluteFilePath(), Qt::CaseInsensitive) == 0;
}

/** 下拉框只放 EVCC（CCU）产品。SECC 固定，不在这里选。 */
const FwmpProduct &selectedEvcc(const QComboBox *box)
{
    if (!box || box->currentIndex() < 0)
        return fwmpProductAt(0);
    return fwmpProductAt(box->currentData().toInt());
}

/** 文件名是否还是「产品_FW」这种默认名。自定义过的名字不要跟着产品改。 */
bool isDefaultFwName(const QString &name)
{
    if (!name.endsWith(QLatin1String("_FW")))
        return false;
    const QString stem = name.left(name.size() - 3);
    for (int i = 0; i < fwmpProductCount(); ++i) {
        const FwmpProduct &product = fwmpProductAt(i);
        if (product.h573 && stem == QLatin1String(product.name))
            return true;
    }
    return false;
}

/** 压缩包在打包名后加 _V2，避免和 V1 的 bin 写到同一个文件。 */
QString compressedBase(const QString &base)
{
    if (base.endsWith(QLatin1String("_V2")))
        return base;
    return base + QStringLiteral("_V2");
}

/** 从 V2 拆包结果里取出这一槽的签名 BIN。没有则返回空。 */
QByteArray pieceFromV2(const FwmpV2Parts &parts, bool secc, bool secure)
{
    if (secc)
        return secure ? parts.seccSecure : parts.seccNonSecure;
    return secure ? parts.ccuSecure : parts.ccuNonSecure;
}

} // namespace

FwmpCompressDialog::FwmpCompressDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowFlags(Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint
                   | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                   | Qt::WindowCloseButtonHint);
    resize(920, 760);
    auto *layout = new QVBoxLayout(this);

    auto *signRow = new QHBoxLayout();
    auto *productLabel = new QLabel(this);
    productLabel->setObjectName(QStringLiteral("productLabel"));
    m_product = new QComboBox(this);
    for (int i = 0; i < fwmpProductCount(); ++i) {
        const FwmpProduct &product = fwmpProductAt(i);
        if (!product.h573)
            continue;
        m_product->addItem(QString::fromLatin1(product.name), i);
    }
    m_versionS = new QLineEdit(this);
    m_versionN = new QLineEdit(this);
    m_versionS->setMaximumWidth(110);
    m_versionN->setMaximumWidth(110);
    m_dev = new QRadioButton(this);
    m_remote = new QRadioButton(this);
    m_dev->setChecked(true);
    auto *versionSLabel = new QLabel(this);
    versionSLabel->setObjectName(QStringLiteral("versionSLabel"));
    auto *versionNLabel = new QLabel(this);
    versionNLabel->setObjectName(QStringLiteral("versionNLabel"));
    signRow->addWidget(productLabel);
    signRow->addWidget(m_product);
    signRow->addWidget(versionSLabel);
    signRow->addWidget(m_versionS);
    signRow->addWidget(versionNLabel);
    signRow->addWidget(m_versionN);
    signRow->addWidget(m_dev);
    signRow->addWidget(m_remote);
    signRow->addStretch();
    layout->addLayout(signRow);

    auto *hint = new QLabel(this);
    hint->setObjectName(QStringLiteral("signHint"));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto *grid = new QGridLayout();
    for (int i = 0; i < 4; ++i) {
        m_slots[i].name = kSlots[i].name;
        m_slots[i].secc = kSlots[i].secc;
        m_slots[i].secure = kSlots[i].secure;
        m_slots[i].size = kSlots[i].size;
        m_slots[i].check = new QCheckBox(QString::fromLatin1(kSlots[i].name), this);
        m_slots[i].path = new QLineEdit(this);
        m_slots[i].browse = new QPushButton(this);
        m_slots[i].browse->setProperty("slot", i);
        grid->addWidget(m_slots[i].check, i, 0);
        grid->addWidget(m_slots[i].path, i, 1);
        grid->addWidget(m_slots[i].browse, i, 2);
        connect(m_slots[i].browse, &QPushButton::clicked, this, &FwmpCompressDialog::browseSlot);
        connect(m_slots[i].path, &QLineEdit::editingFinished, this, &FwmpCompressDialog::saveSettings);
        connect(m_slots[i].check, &QCheckBox::toggled, this, [this](bool) { saveSettings(); });
    }
    layout->addLayout(grid);

    auto *pickRow = new QHBoxLayout();
    auto *all = new QPushButton(this);
    all->setObjectName(QStringLiteral("selectAll"));
    auto *none = new QPushButton(this);
    none->setObjectName(QStringLiteral("selectNone"));
    pickRow->addWidget(all);
    pickRow->addWidget(none);
    pickRow->addStretch();
    layout->addLayout(pickRow);
    connect(all, &QPushButton::clicked, this, [this]() {
        for (Slot &slot : m_slots)
            slot.check->setChecked(true);
    });
    connect(none, &QPushButton::clicked, this, [this]() {
        for (Slot &slot : m_slots)
            slot.check->setChecked(false);
    });

    auto *targetRow = new QHBoxLayout();
    m_family = new QSpinBox(this);
    m_customer = new QSpinBox(this);
    m_model = new QSpinBox(this);
    m_family->setRange(0, 255);
    m_customer->setRange(0, 255);
    m_model->setRange(0, 65535);
    auto *familyLabel = new QLabel(this);
    familyLabel->setObjectName(QStringLiteral("familyLabel"));
    auto *customerLabel = new QLabel(this);
    customerLabel->setObjectName(QStringLiteral("customerLabel"));
    auto *modelLabel = new QLabel(this);
    modelLabel->setObjectName(QStringLiteral("modelLabel"));
    targetRow->addWidget(familyLabel);
    targetRow->addWidget(m_family);
    targetRow->addWidget(customerLabel);
    targetRow->addWidget(m_customer);
    targetRow->addWidget(modelLabel);
    targetRow->addWidget(m_model);
    targetRow->addStretch();
    layout->addLayout(targetRow);

    auto *dirRow = new QHBoxLayout();
    auto *dirLabel = new QLabel(this);
    dirLabel->setObjectName(QStringLiteral("dirLabel"));
    m_directory = new QLineEdit(this);
    auto *dirButton = new QPushButton(this);
    dirButton->setObjectName(QStringLiteral("dirButton"));
    dirRow->addWidget(dirLabel);
    dirRow->addWidget(m_directory, 1);
    dirRow->addWidget(dirButton);
    layout->addLayout(dirRow);
    connect(dirButton, &QPushButton::clicked, this, &FwmpCompressDialog::chooseDirectory);
    connect(m_directory, &QLineEdit::editingFinished, this, &FwmpCompressDialog::saveSettings);
    connect(m_fileName, &QLineEdit::editingFinished, this, &FwmpCompressDialog::saveSettings);

    auto *nameRow = new QHBoxLayout();
    auto *nameLabel = new QLabel(this);
    nameLabel->setObjectName(QStringLiteral("nameLabel"));
    m_fileName = new QLineEdit(this);
    auto *nameHint = new QLabel(this);
    nameHint->setObjectName(QStringLiteral("nameHint"));
    nameRow->addWidget(nameLabel);
    nameRow->addWidget(m_fileName, 1);
    nameRow->addWidget(nameHint);
    layout->addLayout(nameRow);

    auto *actions = new QHBoxLayout();
    m_check = new QPushButton(this);
    m_signed = new QPushButton(this);
    m_v1 = new QPushButton(this);
    m_v2 = new QPushButton(this);
    actions->addWidget(m_check);
    actions->addWidget(m_signed);
    actions->addWidget(m_v1);
    actions->addWidget(m_v2);
    actions->addStretch();
    auto *clearLog = new QPushButton(this);
    clearLog->setObjectName(QStringLiteral("clearLog"));
    actions->addWidget(clearLog);
    layout->addLayout(actions);
    connect(m_check, &QPushButton::clicked, this, &FwmpCompressDialog::runCheck);
    connect(m_signed, &QPushButton::clicked, this, &FwmpCompressDialog::runSigned);
    connect(m_v1, &QPushButton::clicked, this, &FwmpCompressDialog::runV1);
    connect(m_v2, &QPushButton::clicked, this, &FwmpCompressDialog::runV2);

    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    layout->addWidget(m_log, 1);
    connect(clearLog, &QPushButton::clicked, m_log, &QPlainTextEdit::clear);

    m_signer = new FwmpSigner(this);
    connect(m_signer, &FwmpSigner::logReady, this, &FwmpCompressDialog::log);
    connect(m_signer, &FwmpSigner::finished, this, &FwmpCompressDialog::onSignFinished);
    connect(m_product, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        loadVersions();
        const QString name = m_fileName->text().trimmed();
        if (name.isEmpty() || isDefaultFwName(name))
            m_fileName->setText(QString::fromLatin1(selectedEvcc(m_product).name) + QStringLiteral("_FW"));
        saveSettings();
    });
    loadSettings();
    retranslateUi();
    loadVersions();
}

FwmpCompressDialog::~FwmpCompressDialog()
{
    saveSettings();
}

void FwmpCompressDialog::closeEvent(QCloseEvent *event)
{
    saveSettings();
    QDialog::closeEvent(event);
}

void FwmpCompressDialog::setDownloadBusy(bool busy)
{
    m_downloadBusy = busy;
    updateButtons();
}

void FwmpCompressDialog::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QDialog::changeEvent(event);
}

void FwmpCompressDialog::retranslateUi()
{
    setWindowTitle(tr("Sign, pack and compress"));
    findChild<QLabel *>(QStringLiteral("productLabel"))->setText(tr("EVCC (CCU) product:"));
    findChild<QLabel *>(QStringLiteral("versionSLabel"))->setText(tr("EVCC (CCU) S version:"));
    findChild<QLabel *>(QStringLiteral("versionNLabel"))->setText(tr("EVCC (CCU) NS version:"));
    findChild<QLabel *>(QStringLiteral("signHint"))->setText(tr("SECC is fixed and uses DEV-SECC or SECC-AC-1. The product above is only for EVCC (CCU)."));
    findChild<QLabel *>(QStringLiteral("familyLabel"))->setText(tr("ProductFamily"));
    findChild<QLabel *>(QStringLiteral("customerLabel"))->setText(tr("CustNo"));
    findChild<QLabel *>(QStringLiteral("modelLabel"))->setText(tr("ModelId"));
    findChild<QLabel *>(QStringLiteral("dirLabel"))->setText(tr("Output directory"));
    findChild<QLabel *>(QStringLiteral("nameLabel"))->setText(tr("File name"));
    findChild<QLabel *>(QStringLiteral("nameHint"))->setText(tr("Signed files use the component name. S and NS are packed separately. SECC also gets one combined package. The compressed package adds _V2."));
    findChild<QPushButton *>(QStringLiteral("selectAll"))->setText(tr("Select all"));
    findChild<QPushButton *>(QStringLiteral("selectNone"))->setText(tr("Clear"));
    findChild<QPushButton *>(QStringLiteral("dirButton"))->setText(tr("Browse"));
    for (Slot &slot : m_slots)
        slot.browse->setText(tr("Browse"));
    m_dev->setText(tr("Development sign"));
    m_remote->setText(tr("Remote sign"));
    m_check->setText(tr("Check selected inputs"));
    m_signed->setText(tr("Output signed files"));
    m_v1->setText(tr("Output packed files"));
    m_v2->setText(tr("Output compressed package"));
    findChild<QPushButton *>(QStringLiteral("clearLog"))->setText(tr("Clear Log"));
}

void FwmpCompressDialog::loadVersions()
{
    const QString path = QDir(fwmpSignKit()).filePath(QStringLiteral("config.h573"));
    m_versionS->setText(fwmpSignConfig(path, QStringLiteral("MCUBOOT_IMAGE_VERSION_S")));
    m_versionN->setText(fwmpSignConfig(path, QStringLiteral("MCUBOOT_IMAGE_VERSION_NS")));
}

void FwmpCompressDialog::loadSettings()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("FwmpCompress"));
    const int product = settings.value(QStringLiteral("product"), 2).toInt();
    if (product >= 0 && product < m_product->count())
        m_product->setCurrentIndex(product);
    m_family->setValue(settings.value(QStringLiteral("family"), 0).toInt());
    m_customer->setValue(settings.value(QStringLiteral("customer"), 0).toInt());
    m_model->setValue(settings.value(QStringLiteral("model"), 0).toInt());
    m_directory->setText(settings.value(QStringLiteral("directory")).toString());
    m_fileName->setText(settings.value(QStringLiteral("fileName")).toString());
    m_remote->setChecked(settings.value(QStringLiteral("remote"), false).toBool());
    if (!m_remote->isChecked())
        m_dev->setChecked(true);
    for (int i = 0; i < 4; ++i) {
        m_slots[i].check->setChecked(settings.value(QStringLiteral("check%1").arg(i), false).toBool());
        m_slots[i].path->setText(settings.value(QStringLiteral("path%1").arg(i)).toString());
    }
    settings.endGroup();
    if (m_directory->text().trimmed().isEmpty())
        m_directory->setText(QDir::toNativeSeparators(QCoreApplication::applicationDirPath()));
    if (m_fileName->text().trimmed().isEmpty())
        m_fileName->setText(QString::fromLatin1(selectedEvcc(m_product).name) + QStringLiteral("_FW"));
}

void FwmpCompressDialog::saveSettings() const
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("FwmpCompress"));
    settings.setValue(QStringLiteral("product"), m_product->currentIndex());
    settings.setValue(QStringLiteral("family"), m_family->value());
    settings.setValue(QStringLiteral("customer"), m_customer->value());
    settings.setValue(QStringLiteral("model"), m_model->value());
    settings.setValue(QStringLiteral("directory"), m_directory->text());
    settings.setValue(QStringLiteral("fileName"), m_fileName->text());
    settings.setValue(QStringLiteral("remote"), m_remote->isChecked());
    for (int i = 0; i < 4; ++i) {
        settings.setValue(QStringLiteral("check%1").arg(i), m_slots[i].check->isChecked());
        settings.setValue(QStringLiteral("path%1").arg(i), m_slots[i].path->text());
    }
    settings.endGroup();
}

void FwmpCompressDialog::updateButtons()
{
    const bool enable = !m_busy && !m_downloadBusy;
    m_check->setEnabled(enable);
    m_signed->setEnabled(enable);
    m_v1->setEnabled(enable);
    m_v2->setEnabled(enable);
}

void FwmpCompressDialog::browseSlot()
{
    auto *button = qobject_cast<QPushButton *>(sender());
    if (!button)
        return;
    const int index = button->property("slot").toInt();
    if (index < 0 || index >= 4)
        return;
    const QString current = m_slots[index].path->text().trimmed();
    const QString start = current.isEmpty() ? m_directory->text() : QFileInfo(current).absolutePath();
    const QString path = QFileDialog::getOpenFileName(this, tr("Sign, pack and compress"), start,
                                                      tr("Firmware (*.bin *.fwmp);;All files (*)"));
    if (!path.isEmpty()) {
        m_slots[index].path->setText(QDir::toNativeSeparators(path));
        m_slots[index].check->setChecked(true);
        saveSettings();
    }
}

void FwmpCompressDialog::chooseDirectory()
{
    const QString path = QFileDialog::getExistingDirectory(this, tr("Output directory"), m_directory->text());
    if (!path.isEmpty()) {
        m_directory->setText(QDir::toNativeSeparators(path));
        saveSettings();
    }
}

void FwmpCompressDialog::runCheck()
{
    start(Job::Check);
}

void FwmpCompressDialog::runSigned()
{
    start(Job::SignedFiles);
}

void FwmpCompressDialog::runV1()
{
    start(Job::PackV1);
}

void FwmpCompressDialog::runV2()
{
    start(Job::PackV2);
}

void FwmpCompressDialog::start(Job job)
{
    if (m_busy || m_downloadBusy)
        return;
    saveSettings();
    m_job = job;
    m_signQueue.clear();
    QString error;
    if (!gather(&error)) {
        fail(error);
        return;
    }
    if (!modesAgree(&error)) {
        fail(error);
        return;
    }
    if (job == Job::Check) {
        QStringList lines;
        for (const Slot &slot : m_slots) {
            if (!slot.check->isChecked())
                continue;
            if (slot.needsSign)
                lines << tr("%1 still needs signing.").arg(QString::fromLatin1(slot.name));
            else {
                const QByteArray key = modeName(slot.mode).toUtf8();
                lines << tr("%1: %2").arg(QString::fromLatin1(slot.name), tr(key.constData()));
            }
        }
        lines << tr("Checked. Nothing was written.");
        succeed(lines.join(QLatin1Char('\n')));
        return;
    }
    if (!m_signQueue.isEmpty()) {
        m_busy = true;
        m_signing = true;
        updateButtons();
        emit signingChanged(true);
        delete m_temp;
        m_temp = new QTemporaryDir();
        signNext();
        return;
    }
    m_busy = true;
    updateButtons();
    produce();
}

void FwmpCompressDialog::signNext()
{
    if (m_signQueue.isEmpty()) {
        finishSignQueue();
        return;
    }
    m_signSlot = m_signQueue.takeFirst();
    Slot &slot = m_slots[m_signSlot];
    if (!m_temp || !m_temp->isValid()) {
        fail(tr("Cannot write %1: %2").arg(QStringLiteral("temp"), QString()));
        return;
    }
    const QString input = m_temp->filePath(QString::fromLatin1(slot.name) + QStringLiteral(".bin"));
    QFile out(input);
    if (!out.open(QIODevice::WriteOnly) || out.write(slot.toSign) != slot.toSign.size()) {
        fail(tr("Cannot write %1: %2").arg(QDir::toNativeSeparators(input), out.errorString()));
        return;
    }
    out.close();
    const bool remote = m_remote->isChecked();
    FwmpSignRequest request;
    request.remote = remote;
    request.secure = slot.secure;
    request.inputPath = input;
    if (slot.secc) {
        const QString config = QDir(fwmpSignKit()).filePath(QStringLiteral("config.h5f4"));
        const QString key = slot.secure ? QStringLiteral("MCUBOOT_IMAGE_VERSION_S")
                                         : QStringLiteral("MCUBOOT_IMAGE_VERSION_NS");
        request.chip = QStringLiteral("h5f4");
        request.profile = remote ? QStringLiteral("SECC-AC-1") : QStringLiteral("DEV-SECC");
        request.version = fwmpSignConfig(config, key);
    } else {
        const FwmpProduct &product = selectedEvcc(m_product);
        request.chip = QStringLiteral("h573");
        request.profile = QString::fromLatin1(remote ? product.prodProfile : product.devProfile);
        request.version = (slot.secure ? m_versionS : m_versionN)->text().trimmed();
    }
    m_signer->start(request);
}

void FwmpCompressDialog::onSignFinished(bool ok, const QString &message, const QString &signedPath)
{
    if (!m_signing)
        return;
    if (!ok) {
        if (!signedPath.isEmpty() && QFileInfo::exists(signedPath))
            QFile::remove(signedPath);
        fail(message);
        return;
    }
    QFile signedFile(signedPath);
    if (!signedFile.open(QIODevice::ReadOnly)) {
        fail(tr("Cannot read %1").arg(QDir::toNativeSeparators(signedPath)));
        return;
    }
    const QByteArray bytes = signedFile.readAll();
    signedFile.close();
    QFile::remove(signedPath);
    Slot &slot = m_slots[m_signSlot];
    const FwmpImageCheck check = fwmpCheckImage(bytes, slot.size);
    if (check.kind != FwmpImageKind::Signed) {
        fail(check.error.isEmpty() ? tr("Not a signed image.") : check.error);
        return;
    }
    slot.bin = bytes;
    slot.needsSign = false;
    slot.toSign.clear();
    QString error;
    if (!matchKey(&slot, &error)) {
        fail(error);
        return;
    }
    const SignMode want = m_remote->isChecked() ? SignMode::Remote : SignMode::Development;
    if (slot.mode != want) {
        fail(tr("The signed key does not match the selected mode: %1").arg(QString::fromLatin1(slot.name)));
        return;
    }
    signNext();
}

void FwmpCompressDialog::finishSignQueue()
{
    QString error;
    if (!modesAgree(&error)) {
        fail(error);
        return;
    }
    produce();
}

void FwmpCompressDialog::produce()
{
    QString error;
    const QString directory = outputDirectory(&error);
    if (directory.isEmpty()) {
        fail(error);
        return;
    }
    FwmpTarget target;
    target.family = quint8(m_family->value());
    target.customer = quint8(m_customer->value());
    target.model = quint16(m_model->value());
    QStringList inputs;
    for (const Slot &slot : m_slots) {
        if (slot.check->isChecked())
            inputs << QFileInfo(slot.path->text()).absoluteFilePath();
    }
    QStringList outputs;
    QList<QPair<QString, QByteArray>> files;
    const bool wantPack = m_job == Job::PackV1 || m_job == Job::PackV2;
    const bool wantCompress = m_job == Job::PackV2;
    if (m_job == Job::SignedFiles) {
        for (const Slot &slot : m_slots) {
            if (!slot.check->isChecked())
                continue;
            const QString path = QDir(directory).filePath(QString::fromLatin1(slot.name) + QStringLiteral(".bin"));
            outputs << path;
            files.append(qMakePair(path, slot.bin));
        }
    }
    if (wantPack) {
        const QString base = baseName(&error);
        if (base.isEmpty()) {
            fail(error);
            return;
        }
        QByteArray seccS, seccNs, ccuS, ccuNs;
        for (const Slot &slot : m_slots) {
            if (!slot.check->isChecked())
                continue;
            QByteArray *dest = slot.secc ? (slot.secure ? &seccS : &seccNs) : (slot.secure ? &ccuS : &ccuNs);
            *dest = slot.bin;
        }
        for (const Slot &slot : m_slots) {
            if (!slot.check->isChecked())
                continue;
            const QByteArray secure = slot.secure ? slot.bin : QByteArray();
            const QByteArray nonSecure = slot.secure ? QByteArray() : slot.bin;
            const QByteArray packed = fwmpBuildV1(slot.secc, secure, nonSecure, target, &error);
            const QString verified = fwmpVerifyV1(packed, nullptr);
            if (packed.isEmpty() || !verified.isEmpty()) {
                fail(packed.isEmpty() ? error : verified);
                return;
            }
            const QString path = QDir(directory).filePath(base + QLatin1Char('_')
                                                          + QString::fromLatin1(slot.name)
                                                          + QStringLiteral(".bin"));
            outputs << path;
            files.append(qMakePair(path, packed));
        }
        if (!seccS.isEmpty() && !seccNs.isEmpty()) {
            const QByteArray packed = fwmpBuildV1(true, seccS, seccNs, target, &error);
            const QString verified = fwmpVerifyV1(packed, nullptr);
            if (packed.isEmpty() || !verified.isEmpty()) {
                fail(packed.isEmpty() ? error : verified);
                return;
            }
            const QString path = QDir(directory).filePath(base + QStringLiteral("_SECC.bin"));
            outputs << path;
            files.append(qMakePair(path, packed));
        }
        if (wantCompress) {
            FwmpV2Parts parts;
            parts.target = target;
            parts.seccSecure = seccS;
            parts.seccNonSecure = seccNs;
            parts.ccuSecure = ccuS;
            parts.ccuNonSecure = ccuNs;
            QString detail;
            const QByteArray compressed = fwmpBuildV2(parts, &detail, &error);
            if (compressed.isEmpty()) {
                fail(error.isEmpty() ? tr("FWMP does not follow the package rules.") : error);
                return;
            }
            const QString packedName = compressedBase(base);
            const QString binPath = QDir(directory).filePath(packedName + QStringLiteral(".bin"));
            const QString txtPath = QDir(directory).filePath(packedName + QStringLiteral(".txt"));
            outputs << binPath << txtPath;
            files.append(qMakePair(binPath, compressed));
            files.append(qMakePair(txtPath, detail.toUtf8()));
        }
    }
    for (const QString &output : outputs) {
        for (const QString &input : inputs) {
            if (samePath(output, input)) {
                fail(tr("Output would overwrite an input: %1").arg(QDir::toNativeSeparators(output)));
                return;
            }
        }
    }
    if (!confirmOverwrite(outputs)) {
        endJob();
        return;
    }
    QStringList written;
    for (const auto &file : files) {
        if (!writeFile(file.first, file.second, &error)) {
            for (const QString &path : written)
                QFile::remove(path);
            fail(error);
            return;
        }
        written << file.first;
    }
    QStringList lines;
    for (const QString &path : written)
        lines << tr("Wrote %1").arg(QDir::toNativeSeparators(path));
    succeed(lines.join(QLatin1Char('\n')));
    endJob();
}

void FwmpCompressDialog::endJob()
{
    delete m_temp;
    m_temp = nullptr;
    const bool wasSigning = m_signing;
    m_busy = false;
    m_signing = false;
    m_signSlot = -1;
    updateButtons();
    if (wasSigning)
        emit signingChanged(false);
}

void FwmpCompressDialog::fail(const QString &message)
{
    log(message);
    QMessageBox::warning(this, tr("Sign, pack and compress"), message);
    endJob();
}

void FwmpCompressDialog::succeed(const QString &message)
{
    log(message);
    QMessageBox::information(this, tr("Sign, pack and compress"), message);
}

void FwmpCompressDialog::log(const QString &text)
{
    m_log->moveCursor(QTextCursor::End);
    m_log->insertPlainText(text.endsWith(QLatin1Char('\n')) ? text : text + QLatin1Char('\n'));
    m_log->moveCursor(QTextCursor::End);
}

bool FwmpCompressDialog::gather(QString *error)
{
    m_signQueue.clear();
    QStringList seen;
    bool any = false;
    for (int i = 0; i < 4; ++i) {
        Slot &slot = m_slots[i];
        slot.bin.clear();
        slot.toSign.clear();
        slot.needsSign = false;
        slot.mode = SignMode::None;
        if (!slot.check->isChecked())
            continue;
        any = true;
        const QString path = slot.path->text().trimmed();
        if (path.isEmpty() || !QFileInfo::exists(path)) {
            if (error)
                *error = tr("Cannot read %1").arg(path.isEmpty() ? QString::fromLatin1(slot.name) : QDir::toNativeSeparators(path));
            return false;
        }
        const QString key = QFileInfo(path).absoluteFilePath().toLower();
        if (seen.contains(key)) {
            if (error)
                *error = tr("The same file is selected more than once.");
            return false;
        }
        seen << key;
        if (!classifySlot(&slot, error))
            return false;
        if (slot.needsSign)
            m_signQueue.append(i);
    }
    if (!any) {
        if (error)
            *error = tr("At least one image must be selected.");
        return false;
    }
    return true;
}

bool FwmpCompressDialog::modesAgree(QString *error) const
{
    SignMode seen = SignMode::None;
    QStringList lines;
    for (const Slot &slot : m_slots) {
        if (!slot.check->isChecked())
            continue;
        const QString name = QString::fromLatin1(slot.name);
        if (slot.needsSign) {
            lines << tr("%1 still needs signing.").arg(name);
            continue;
        }
        const QByteArray key = modeName(slot.mode).toUtf8();
        lines << tr("%1: %2").arg(name, tr(key.constData()));
        if (slot.mode == SignMode::None) {
            if (error)
                *error = tr("%1: %2").arg(name, tr("Unknown signature")) + QLatin1Char('\n') + lines.join(QLatin1Char('\n'));
            return false;
        }
        if (seen != SignMode::None && seen != slot.mode) {
            if (error)
                *error = tr("Signatures do not match. Use development signatures for every image, or remote signatures for every image.")
                    + QLatin1Char('\n') + lines.join(QLatin1Char('\n'));
            return false;
        }
        seen = slot.mode;
    }
    const SignMode want = m_remote->isChecked() ? SignMode::Remote : SignMode::Development;
    if (seen != SignMode::None && seen != want) {
        const QByteArray selected = modeName(want).toUtf8();
        if (error)
            *error = tr("The selected signature mode does not match the file.")
                + QLatin1Char('\n') + tr("Selected: %1").arg(tr(selected.constData()))
                + QLatin1Char('\n') + lines.join(QLatin1Char('\n'));
        return false;
    }
    return true;
}

QString FwmpCompressDialog::modeName(SignMode mode) const
{
    if (mode == SignMode::Development)
        return QStringLiteral("Development signature");
    if (mode == SignMode::Remote)
        return QStringLiteral("Remote signature");
    return QStringLiteral("Unknown signature");
}

bool FwmpCompressDialog::classifySlot(Slot *slot, QString *error)
{
    QFile file(slot->path->text().trimmed());
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("Cannot read %1").arg(QDir::toNativeSeparators(slot->path->text().trimmed()));
        return false;
    }
    const QByteArray bytes = file.readAll();
    file.close();
    if (bytes.startsWith("FWMP") && bytes.size() >= 5) {
        QByteArray piece;
        if (quint8(bytes.at(4)) == 2) {
            FwmpV2Parts parts;
            const QString verified = fwmpVerifyV2(bytes, &parts);
            if (!verified.isEmpty()) {
                if (error)
                    *error = verified;
                return false;
            }
            piece = pieceFromV2(parts, slot->secc, slot->secure);
        } else if (quint8(bytes.at(4)) == 1) {
            FwmpV1Parts parts;
            const QString verified = fwmpVerifyV1(bytes, &parts);
            if (!verified.isEmpty()) {
                if (error)
                    *error = verified;
                return false;
            }
            if (parts.secc != slot->secc) {
                if (error)
                    *error = tr("The package does not contain %1.").arg(QString::fromLatin1(slot->name));
                return false;
            }
            piece = slot->secure ? parts.secure : parts.nonSecure;
        } else {
            if (error)
                *error = tr("FWMP does not follow the package rules.");
            return false;
        }
        if (piece.isEmpty()) {
            if (error)
                *error = tr("The package does not contain %1.").arg(QString::fromLatin1(slot->name));
            return false;
        }
        slot->bin = piece;
        return matchKey(slot, error);
    }
    const FwmpImageCheck check = fwmpCheckImage(bytes, slot->size);
    if (check.kind == FwmpImageKind::Signed) {
        slot->bin = bytes;
        return matchKey(slot, error);
    }
    if (check.kind == FwmpImageKind::Unsigned) {
        slot->toSign = bytes;
        slot->needsSign = true;
        return true;
    }
    if (error)
        *error = check.error.isEmpty() ? tr("Not a signed image.") : check.error;
    return false;
}

bool FwmpCompressDialog::matchKey(Slot *slot, QString *error) const
{
    const QString kit = fwmpSignKit();
    QString devProfile;
    QString remoteProfile;
    if (slot->secc) {
        devProfile = QStringLiteral("DEV-SECC");
        remoteProfile = QStringLiteral("SECC-AC-1");
    } else {
        const FwmpProduct &product = selectedEvcc(m_product);
        devProfile = QString::fromLatin1(product.devProfile);
        remoteProfile = QString::fromLatin1(product.prodProfile);
    }
    QByteArray devHash;
    QByteArray remoteHash;
    if (!fwmpPemHash(fwmpKeyPem(kit, devProfile, slot->secure), &devHash, error)
        || !fwmpPemHash(fwmpKeyPem(kit, remoteProfile, slot->secure), &remoteHash, error))
        return false;
    const FwmpSignMode mode = fwmpImageSignMode(fwmpImageKeyHash(slot->bin), devHash, remoteHash);
    if (mode == FwmpSignMode::Unknown) {
        if (error)
            *error = tr("%1: %2").arg(QString::fromLatin1(slot->name), tr("Unknown signature"));
        return false;
    }
    slot->mode = mode == FwmpSignMode::Development ? SignMode::Development : SignMode::Remote;
    return true;
}

QString FwmpCompressDialog::outputDirectory(QString *error) const
{
    const QString directory = m_directory->text().trimmed();
    if (directory.isEmpty() || !QDir().mkpath(directory)) {
        if (error)
            *error = tr("Select an output directory.");
        return QString();
    }
    return QFileInfo(directory).absoluteFilePath();
}

QString FwmpCompressDialog::baseName(QString *error) const
{
    QString name = m_fileName->text().trimmed();
    if (name.endsWith(QLatin1String(".bin"), Qt::CaseInsensitive) || name.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive))
        name.chop(4);
    if (name.isEmpty() || name.contains(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")))) {
        if (error)
            *error = tr("Invalid file name.");
        return QString();
    }
    return name;
}

bool FwmpCompressDialog::confirmOverwrite(const QStringList &paths)
{
    QStringList existing;
    for (const QString &path : paths) {
        if (QFileInfo::exists(path))
            existing << QDir::toNativeSeparators(path);
    }
    if (existing.isEmpty())
        return true;
    const auto answer = QMessageBox::question(this, tr("Sign, pack and compress"),
                                              tr("Replace the existing output?") + QLatin1Char('\n') + existing.join(QLatin1Char('\n')));
    return answer == QMessageBox::Yes;
}

bool FwmpCompressDialog::writeFile(const QString &path, const QByteArray &data, QString *error) const
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) {
        if (error)
            *error = tr("Cannot write %1: %2").arg(QDir::toNativeSeparators(path), file.errorString());
        file.remove();
        return false;
    }
    file.close();
    QFile check(path);
    if (!check.open(QIODevice::ReadOnly) || check.readAll() != data) {
        if (error)
            *error = tr("Cannot write %1: %2").arg(QDir::toNativeSeparators(path), check.errorString());
        QFile::remove(path);
        return false;
    }
    return true;
}
