#include "ModbusSlavePanel.h"
#include "ModbusSlave.h"
#include "ProtocolUtils.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QRegExp>
#include <QRegExpValidator>
#include <QStyledItemDelegate>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace {

/** 和上一拍不同的值用这个底色标出来。 */
const QColor kChanged(255, 243, 205);

/** 十进制或十六进制文本解析成 0 到 65535。带 0x 或字母时按十六进制。 */
bool parseU16(const QString &text, int *out)
{
    QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return false;
    int base = 10;
    if (trimmed.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        trimmed = trimmed.mid(2);
        base = 16;
    } else {
        for (const QChar ch : trimmed) {
            const bool hex = (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
                             || (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
            if (hex) {
                base = 16;
                break;
            }
        }
    }
    bool ok = false;
    const uint value = trimmed.toUInt(&ok, base);
    if (!ok || value > 65535)
        return false;
    *out = static_cast<int>(value);
    return true;
}

/** 地址、十六进制值、十进制值、备注。从站和主站各用一张。 */
constexpr int kColAddr = 0;
constexpr int kColHex = 1;
constexpr int kColDec = 2;
constexpr int kColNote = 3;

/** 文本按十六进制解析成 0 到 65535。可以带 0x。 */
bool parseHex(const QString &text, int *out)
{
    QString trimmed = text.trimmed();
    if (trimmed.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        trimmed = trimmed.mid(2);
    if (trimmed.isEmpty())
        return false;
    bool ok = false;
    const uint value = trimmed.toUInt(&ok, 16);
    if (!ok || value > 65535)
        return false;
    *out = static_cast<int>(value);
    return true;
}

/** 文本按十进制解析成 0 到 65535。只接受数字。 */
bool parseDec(const QString &text, int *out)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return false;
    for (const QChar ch : trimmed) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return false;
    }
    bool ok = false;
    const uint value = trimmed.toUInt(&ok, 10);
    if (!ok || value > 65535)
        return false;
    *out = static_cast<int>(value);
    return true;
}

/** 四位大写十六进制。 */
QString formatHex(int value)
{
    return QString::number(value, 16).rightJustified(4, QLatin1Char('0')).toUpper();
}

/** 把同一行的十六进制和十进制写成同一个数。调用方负责挡住信号。 */
void writeValuePair(QTableWidget *table, int row, int value)
{
    auto *hexItem = table->item(row, kColHex);
    auto *decItem = table->item(row, kColDec);
    if (!hexItem) {
        hexItem = new QTableWidgetItem;
        table->setItem(row, kColHex, hexItem);
    }
    if (!decItem) {
        decItem = new QTableWidgetItem;
        table->setItem(row, kColDec, decItem);
    }
    hexItem->setText(formatHex(value));
    decItem->setText(QString::number(value));
}

/** 用户改了一列，另一列跟着变成同一个数。 */
void syncValueColumns(QTableWidget *table, int row, int column)
{
    int value = 0;
    if (column == kColHex) {
        const QTableWidgetItem *hexItem = table->item(row, kColHex);
        if (!hexItem || !parseHex(hexItem->text(), &value))
            return;
    } else if (column == kColDec) {
        const QTableWidgetItem *decItem = table->item(row, kColDec);
        if (!decItem || !parseDec(decItem->text(), &value))
            return;
    } else {
        return;
    }
    const bool blocked = table->blockSignals(true);
    if (column == kColHex) {
        auto *decItem = table->item(row, kColDec);
        if (!decItem) {
            decItem = new QTableWidgetItem;
            table->setItem(row, kColDec, decItem);
        }
        decItem->setText(QString::number(value));
    } else {
        auto *hexItem = table->item(row, kColHex);
        if (!hexItem) {
            hexItem = new QTableWidgetItem;
            table->setItem(row, kColHex, hexItem);
        }
        hexItem->setText(formatHex(value));
    }
    table->blockSignals(blocked);
}

/** 读出这一行的数值。十进制能解析就用十进制，否则用十六进制。 */
bool rowValue(const QTableWidget *table, int row, int *out)
{
    const QTableWidgetItem *decItem = table->item(row, kColDec);
    if (decItem && parseDec(decItem->text(), out))
        return true;
    const QTableWidgetItem *hexItem = table->item(row, kColHex);
    return hexItem && parseHex(hexItem->text(), out);
}

/** 限制地址和数值只能输入对应进制。空的或超过 65535 的不写回表格。 */
class RegisterDelegate : public QStyledItemDelegate
{
public:
    explicit RegisterDelegate(bool addressIsHex, QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
        , m_addressIsHex(addressIsHex)
    {
    }

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const bool hex = index.column() == kColHex || (index.column() == kColAddr && m_addressIsHex);
        const bool dec = index.column() == kColDec || (index.column() == kColAddr && !m_addressIsHex);
        if (!hex && !dec)
            return QStyledItemDelegate::createEditor(parent, option, index);
        auto *edit = new QLineEdit(parent);
        if (hex)
            edit->setValidator(new QRegExpValidator(QRegExp(QStringLiteral("^(0[xX])?[0-9A-Fa-f]{0,4}$")), edit));
        else
            edit->setValidator(new QRegExpValidator(QRegExp(QStringLiteral("^[0-9]{0,5}$")), edit));
        return edit;
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override
    {
        auto *edit = qobject_cast<QLineEdit *>(editor);
        if (!edit) {
            QStyledItemDelegate::setModelData(editor, model, index);
            return;
        }
        if (index.column() == kColNote) {
            QStyledItemDelegate::setModelData(editor, model, index);
            return;
        }
        const QString text = edit->text().trimmed();
        int value = 0;
        const bool hex = index.column() == kColHex || (index.column() == kColAddr && m_addressIsHex);
        if (!(hex ? parseHex(text, &value) : parseDec(text, &value)))
            return;
        model->setData(index, text, Qt::EditRole);
    }

private:
    bool m_addressIsHex = true;
};

/** 地址、十六进制值、十进制值、备注。从站地址按十六进制，主站地址按十进制。 */
QTableWidget *makeTable(QWidget *parent, bool addressIsHex)
{
    auto *table = new QTableWidget(parent);
    table->setColumnCount(4);
    table->setFont(QFont(QStringLiteral("Consolas"), 9));
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setSectionResizeMode(kColAddr, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(kColHex, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(kColDec, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(kColNote, QHeaderView::Stretch);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed | QAbstractItemView::AnyKeyPressed);
    table->setItemDelegate(new RegisterDelegate(addressIsHex, table));
    return table;
}

} // namespace

ModbusSlavePanel::ModbusSlavePanel(QWidget *parent)
    : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setSpacing(4);
    root->setContentsMargins(4, 4, 4, 4);

    auto *bar = new QHBoxLayout();
    bar->setSpacing(4);
    m_enable = new QCheckBox(this);
    bar->addWidget(m_enable);
    m_addrLabel = new QLabel(this);
    bar->addWidget(m_addrLabel);
    m_addr = new QSpinBox(this);
    m_addr->setRange(1, 247);
    m_addr->setValue(1);
    m_addr->setMaximumWidth(70);
    bar->addWidget(m_addr);
    m_delayLabel = new QLabel(this);
    bar->addWidget(m_delayLabel);
    m_delay = new QSpinBox(this);
    m_delay->setRange(0, 1000);
    m_delay->setValue(10);
    m_delay->setSuffix(tr("ms"));
    m_delay->setMaximumWidth(80);
    bar->addWidget(m_delay);
    bar->addStretch();
    m_addCount = new QSpinBox(this);
    m_addCount->setRange(1, 125);
    m_addCount->setValue(1);
    m_addCount->setMaximumWidth(70);
    bar->addWidget(m_addCount);
    m_addBtn = new QPushButton(this);
    m_addBtn->setMaximumWidth(55);
    bar->addWidget(m_addBtn);
    m_delBtn = new QPushButton(this);
    m_delBtn->setMaximumWidth(55);
    bar->addWidget(m_delBtn);
    root->addLayout(bar);

    m_table = makeTable(this, true);
    root->addWidget(m_table, 1);
    m_hint = new QLabel(this);
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral("QLabel { color: #c62828; }"));
    root->addWidget(m_hint);

    connect(m_enable, &QCheckBox::toggled, this, &ModbusSlavePanel::configChanged);
    connect(m_addr, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { emit configChanged(); });
    connect(m_delay, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { emit configChanged(); });
    connect(m_addBtn, &QPushButton::clicked, this, &ModbusSlavePanel::addSimulatedRegisters);
    connect(m_delBtn, &QPushButton::clicked, this, &ModbusSlavePanel::deleteRow);
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (item)
            syncValueColumns(m_table, item->row(), item->column());
        markDuplicateAddresses();
        emit configChanged();
    });
    retranslateUi();
}

ModbusMasterPanel::ModbusMasterPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setSpacing(4);
    root->setContentsMargins(4, 4, 4, 4);

    auto *bar = new QHBoxLayout();
    bar->setSpacing(4);
    m_deviceLabel = new QLabel(this);
    bar->addWidget(m_deviceLabel);
    m_device = new QSpinBox(this);
    m_device->setRange(1, 247);
    m_device->setValue(1);
    m_device->setMaximumWidth(70);
    bar->addWidget(m_device);
    m_kind = new QComboBox(this);
    m_kind->addItem(QString());
    m_kind->addItem(QString());
    bar->addWidget(m_kind);
    m_startLabel = new QLabel(this);
    bar->addWidget(m_startLabel);
    m_start = new QSpinBox(this);
    m_start->setRange(0, 65535);
    m_start->setMaximumWidth(80);
    bar->addWidget(m_start);
    m_countLabel = new QLabel(this);
    bar->addWidget(m_countLabel);
    m_count = new QSpinBox(this);
    m_count->setRange(1, 125);
    m_count->setValue(1);
    m_count->setMaximumWidth(70);
    bar->addWidget(m_count);
    m_readBtn = new QPushButton(this);
    bar->addWidget(m_readBtn);
    m_writeBtn = new QPushButton(this);
    bar->addWidget(m_writeBtn);
    bar->addStretch();
    root->addLayout(bar);

    auto *pollBar = new QHBoxLayout();
    pollBar->setSpacing(4);
    m_poll = new QCheckBox(this);
    pollBar->addWidget(m_poll);
    m_pollMs = new QSpinBox(this);
    m_pollMs->setRange(200, 60000);
    m_pollMs->setValue(1000);
    m_pollMs->setSuffix(tr("ms"));
    m_pollMs->setMaximumWidth(90);
    pollBar->addWidget(m_pollMs);
    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    pollBar->addWidget(m_status, 1);
    root->addLayout(pollBar);

    m_table = makeTable(this, false);
    root->addWidget(m_table, 1);
    m_frame = new QLabel(this);
    m_frame->setWordWrap(true);
    m_frame->setStyleSheet(QStringLiteral("QLabel { color: #666666; }"));
    root->addWidget(m_frame);

    m_pollTimer = new QTimer(this);
    connect(m_readBtn, &QPushButton::clicked, this, [this]() { readMaster(true); });
    connect(m_writeBtn, &QPushButton::clicked, this, &ModbusMasterPanel::writeMaster);
    connect(m_kind, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        m_writeBtn->setEnabled(index == 0);
    });
    connect(m_poll, &QCheckBox::toggled, this, [this](bool on) {
        if (on && m_linkReady)
            m_pollTimer->start(m_pollMs->value());
        else
            m_pollTimer->stop();
    });
    connect(m_pollMs, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int ms) {
        if (m_poll->isChecked() && m_linkReady)
            m_pollTimer->start(ms);
    });
    connect(m_pollTimer, &QTimer::timeout, this, &ModbusMasterPanel::onPoll);
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (item)
            syncValueColumns(m_table, item->row(), item->column());
    });
    retranslateUi();
}

void ModbusMasterPanel::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}

void ModbusMasterPanel::retranslateUi()
{
    m_deviceLabel->setText(tr("Device Address:"));
    m_kind->setItemText(0, tr("Holding Register"));
    m_kind->setItemText(1, tr("Input Register"));
    m_startLabel->setText(tr("Start:"));
    m_countLabel->setText(tr("Count:"));
    m_readBtn->setText(tr("Read"));
    m_writeBtn->setText(tr("Write"));
    m_poll->setText(tr("Timed Read"));
    m_pollMs->setSuffix(tr("ms"));
    m_table->setHorizontalHeaderLabels({tr("Address"), tr("Hex Value"), tr("Dec Value"), tr("Note")});
}

void ModbusMasterPanel::load(QSettings &settings)
{
    m_device->setValue(settings.value(QStringLiteral("masterUnit"), 1).toInt());
    m_kind->setCurrentIndex(settings.value(QStringLiteral("masterInput"), false).toBool() ? 1 : 0);
    m_start->setValue(settings.value(QStringLiteral("masterStart"), 0).toInt());
    m_count->setValue(settings.value(QStringLiteral("masterCount"), 1).toInt());
    m_pollMs->setValue(settings.value(QStringLiteral("masterPollMs"), 1000).toInt());
    m_poll->setChecked(false);
}

void ModbusMasterPanel::save(QSettings &settings) const
{
    settings.setValue(QStringLiteral("masterUnit"), m_device->value());
    settings.setValue(QStringLiteral("masterInput"), m_kind->currentIndex() == 1);
    settings.setValue(QStringLiteral("masterStart"), m_start->value());
    settings.setValue(QStringLiteral("masterCount"), m_count->value());
    settings.setValue(QStringLiteral("masterPollMs"), m_pollMs->value());
}

void ModbusMasterPanel::setSession(ModbusSession *session)
{
    m_session = session;
    if (!m_session)
        return;
    connect(m_session, &ModbusSession::masterReady, this, [this](const QByteArray &adu, bool) { showFrame(adu); });
    connect(m_session, &ModbusSession::masterDone, this, &ModbusMasterPanel::onMasterDone);
}

bool ModbusSlavePanel::enabled() const
{
    return m_enable->isChecked();
}

int ModbusSlavePanel::unitId() const
{
    return m_addr->value();
}

int ModbusSlavePanel::delayMs() const
{
    return m_delay->value();
}

QMap<int, quint16> ModbusSlavePanel::registers() const
{
    QMap<int, quint16> rows;
    for (int i = 0; i < m_table->rowCount(); ++i) {
        const QTableWidgetItem *addrItem = m_table->item(i, kColAddr);
        int address = 0;
        int value = 0;
        if (!addrItem || !parseU16(addrItem->text(), &address) || !rowValue(m_table, i, &value))
            continue;
        if (rows.contains(address))
            continue;
        rows.insert(address, static_cast<quint16>(value));
    }
    return rows;
}

void ModbusMasterPanel::setLinkReady(bool ready, const QString &closedHint)
{
    m_closedHint = closedHint;
    if (m_linkKnown && ready == m_linkReady)
        return;
    m_linkKnown = true;
    m_linkReady = ready;
    if (!ready) {
        m_pollTimer->stop();
        m_status->setText(closedHint);
        return;
    }
    if (m_poll->isChecked())
        m_pollTimer->start(m_pollMs->value());
}

void ModbusSlavePanel::load(QSettings &settings)
{
    const bool seeded = settings.value(QStringLiteral("modbusSeeded"), false).toBool();
    m_enable->blockSignals(true);
    m_addr->blockSignals(true);
    m_delay->blockSignals(true);
    m_table->blockSignals(true);
    m_enable->setChecked(settings.value(QStringLiteral("modbusEnable"), false).toBool());
    m_addr->setValue(settings.value(QStringLiteral("modbusUnit"), 1).toInt());
    m_delay->setValue(settings.value(QStringLiteral("modbusDelay"), 10).toInt());
    m_table->setRowCount(0);
    const int count = settings.beginReadArray(QStringLiteral("modbusRegs"));
    for (int i = 0; i < count; ++i) {
        settings.setArrayIndex(i);
        int number = 0;
        parseU16(settings.value(QStringLiteral("value")).toString(), &number);
        addRow(settings.value(QStringLiteral("addr")).toString(),
               number,
               settings.value(QStringLiteral("note")).toString());
    }
    settings.endArray();
    if (!seeded)
        ensureExamples();
    m_table->blockSignals(false);
    m_delay->blockSignals(false);
    m_addr->blockSignals(false);
    m_enable->blockSignals(false);
    markDuplicateAddresses();
}

void ModbusSlavePanel::save(QSettings &settings) const
{
    settings.setValue(QStringLiteral("modbusEnable"), m_enable->isChecked());
    settings.setValue(QStringLiteral("modbusSeeded"), true);
    settings.setValue(QStringLiteral("modbusUnit"), m_addr->value());
    settings.setValue(QStringLiteral("modbusDelay"), m_delay->value());
    settings.beginWriteArray(QStringLiteral("modbusRegs"));
    for (int i = 0; i < m_table->rowCount(); ++i) {
        settings.setArrayIndex(i);
        const QTableWidgetItem *addrItem = m_table->item(i, kColAddr);
        const QTableWidgetItem *noteItem = m_table->item(i, kColNote);
        int value = 0;
        rowValue(m_table, i, &value);
        settings.setValue(QStringLiteral("addr"), addrItem ? addrItem->text() : QString());
        settings.setValue(QStringLiteral("value"), QString::number(value));
        settings.setValue(QStringLiteral("note"), noteItem ? noteItem->text() : QString());
    }
    settings.endArray();
}

void ModbusSlavePanel::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}

void ModbusSlavePanel::retranslateUi()
{
    m_enable->setText(tr("Enable"));
    m_addrLabel->setText(tr("Slave Address:"));
    m_delayLabel->setText(tr("Reply Delay:"));
    m_delay->setSuffix(tr("ms"));
    m_addBtn->setText(tr("Add"));
    m_addCount->setToolTip(tr("How many registers to add"));
    m_delBtn->setText(tr("Del"));
    m_table->setHorizontalHeaderLabels({tr("Address"), tr("Hex Value"), tr("Dec Value"), tr("Note")});
}

void ModbusSlavePanel::addSimulatedRegisters()
{
    QSet<int> used;
    int next = 0;
    for (int i = 0; i < m_table->rowCount(); ++i) {
        const QTableWidgetItem *addrItem = m_table->item(i, 0);
        int address = 0;
        if (!addrItem || !parseU16(addrItem->text(), &address))
            continue;
        used.insert(address);
        if (address >= next)
            next = address + 1;
    }
    const int count = m_addCount->value();
    for (int i = 0; i < count; ++i) {
        while (used.contains(next) && next <= 65535)
            ++next;
        if (next > 65535)
            break;
        addRow(formatAddress(next), 0, QString());
        used.insert(next);
        ++next;
    }
    markDuplicateAddresses();
    emit configChanged();
}

QString ModbusSlavePanel::formatAddress(int address) const
{
    return QString::number(address, 16).rightJustified(4, QLatin1Char('0')).toUpper();
}

void ModbusSlavePanel::ensureExamples()
{
    bool placeholder = m_table->rowCount() == 0;
    if (!placeholder) {
        placeholder = true;
        for (int i = 0; i < m_table->rowCount(); ++i) {
            const QTableWidgetItem *addrItem = m_table->item(i, kColAddr);
            const QTableWidgetItem *noteItem = m_table->item(i, kColNote);
            int address = 0;
            int value = 0;
            const bool addrOk = addrItem && parseU16(addrItem->text(), &address);
            const bool valueOk = rowValue(m_table, i, &value);
            const bool noteEmpty = !noteItem || noteItem->text().trimmed().isEmpty();
            if (!addrOk || address != 0 || !valueOk || value != 0 || !noteEmpty) {
                placeholder = false;
                break;
            }
        }
    }
    if (!placeholder)
        return;
    m_table->setRowCount(0);
    for (int address = 0; address < 10; ++address) {
        const int value = QRandomGenerator::global()->bounded(65536);
        addRow(formatAddress(address), value, QString());
    }
}

void ModbusSlavePanel::markDuplicateAddresses()
{
    const bool blocked = m_table->blockSignals(true);
    QHash<int, int> seen;
    bool duplicate = false;
    for (int i = 0; i < m_table->rowCount(); ++i) {
        QTableWidgetItem *addrItem = m_table->item(i, 0);
        if (!addrItem)
            continue;
        addrItem->setBackground(QBrush());
        int address = 0;
        if (!parseU16(addrItem->text(), &address))
            continue;
        if (seen.contains(address)) {
            duplicate = true;
            addrItem->setBackground(QColor(255, 205, 210));
            QTableWidgetItem *first = m_table->item(seen.value(address), 0);
            if (first)
                first->setBackground(QColor(255, 205, 210));
        } else {
            seen.insert(address, i);
        }
    }
    if (m_hint)
        m_hint->setText(duplicate ? tr("Duplicate register address") : QString());
    m_table->blockSignals(blocked);
}

void ModbusSlavePanel::applyWritten(const QMap<int, quint16> &values)
{
    const bool blocked = m_table->blockSignals(true);
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        for (int row = 0; row < m_table->rowCount(); ++row) {
            const QTableWidgetItem *addrItem = m_table->item(row, kColAddr);
            int address = 0;
            if (!addrItem || !parseU16(addrItem->text(), &address) || address != it.key())
                continue;
            writeValuePair(m_table, row, it.value());
            break;
        }
    }
    m_table->blockSignals(blocked);
}

void ModbusSlavePanel::addRow(const QString &address, int value, const QString &note)
{
    const bool blocked = m_table->blockSignals(true);
    const int row = m_table->rowCount();
    m_table->insertRow(row);
    m_table->setItem(row, kColAddr, new QTableWidgetItem(address));
    m_table->setItem(row, kColHex, new QTableWidgetItem);
    m_table->setItem(row, kColDec, new QTableWidgetItem);
    writeValuePair(m_table, row, value);
    m_table->setItem(row, kColNote, new QTableWidgetItem(note));
    m_table->blockSignals(blocked);
}

void ModbusSlavePanel::deleteRow()
{
    const QList<QTableWidgetSelectionRange> ranges = m_table->selectedRanges();
    if (ranges.isEmpty()) {
        if (m_table->rowCount() > 0)
            m_table->removeRow(m_table->rowCount() - 1);
    } else {
        for (int i = ranges.size() - 1; i >= 0; --i) {
            for (int row = ranges.at(i).bottomRow(); row >= ranges.at(i).topRow(); --row)
                m_table->removeRow(row);
        }
    }
    markDuplicateAddresses();
    emit configChanged();
}

bool ModbusMasterPanel::masterRange(int *start, int *count) const
{
    const int from = m_start->value();
    const int qty = m_count->value();
    if (from > 65535 - (qty - 1))
        return false;
    *start = from;
    *count = qty;
    return true;
}

void ModbusMasterPanel::setMasterStatus(const QString &english)
{
    if (english.isEmpty()) {
        m_status->clear();
        return;
    }
    const QByteArray key = english.toUtf8();
    m_status->setText(tr(key.constData()));
}

void ModbusMasterPanel::readMaster(bool showLog)
{
    if (!m_session)
        return;
    if (!m_linkReady) {
        m_status->setText(m_closedHint);
        return;
    }
    int start = 0;
    int count = 0;
    if (!masterRange(&start, &count)) {
        setMasterStatus(QStringLiteral("Range is too long"));
        return;
    }
    if (showLog && m_session->masterBusy()) {
        setMasterStatus(QStringLiteral("Busy"));
        return;
    }
    if (!showLog && m_session->masterBusy())
        return;
    for (int i = 0; i < m_table->rowCount(); ++i) {
        const QTableWidgetItem *addrItem = m_table->item(i, kColAddr);
        const QTableWidgetItem *noteItem = m_table->item(i, kColNote);
        int address = 0;
        if (addrItem && parseU16(addrItem->text(), &address))
            m_notes.insert(address, noteItem ? noteItem->text() : QString());
    }
    m_session->readRegisters(m_device->value(), m_kind->currentIndex() == 1, start, count, showLog);
    if (showLog)
        setMasterStatus(QStringLiteral("Reading..."));
}

void ModbusMasterPanel::writeMaster()
{
    if (!m_session || m_kind->currentIndex() != 0)
        return;
    if (!m_linkReady) {
        m_status->setText(m_closedHint);
        return;
    }
    QMap<int, quint16> dirty;
    for (int i = 0; i < m_table->rowCount(); ++i) {
        const QTableWidgetItem *addrItem = m_table->item(i, kColAddr);
        int address = 0;
        int value = 0;
        if (!addrItem || !parseU16(addrItem->text(), &address) || !rowValue(m_table, i, &value))
            continue;
        if (m_committed.contains(address) && m_committed.value(address) == static_cast<quint16>(value))
            continue;
        dirty.insert(address, static_cast<quint16>(value));
    }
    if (dirty.isEmpty()) {
        setMasterStatus(QStringLiteral("Nothing to write"));
        return;
    }
    int runStart = -1;
    QVector<quint16> run;
    auto flush = [this, &runStart, &run]() {
        if (run.isEmpty() || !m_session)
            return;
        m_session->writeRegisters(m_device->value(), runStart, run, true);
        run.clear();
    };
    for (auto it = dirty.constBegin(); it != dirty.constEnd(); ++it) {
        if (run.isEmpty()) {
            runStart = it.key();
            run.append(it.value());
            continue;
        }
        if (it.key() == runStart + run.size()) {
            run.append(it.value());
            continue;
        }
        flush();
        runStart = it.key();
        run.append(it.value());
    }
    flush();
    setMasterStatus(QStringLiteral("Writing..."));
}

void ModbusMasterPanel::onPoll()
{
    readMaster(false);
}

void ModbusMasterPanel::showFrame(const QByteArray &adu)
{
    m_frame->setText(ProtocolUtils::bytesToHexString(adu));
}

void ModbusMasterPanel::onMasterDone(bool isRead, bool ok, const QString &reason, int start, const QVector<quint16> &values)
{
    if (!ok) {
        setMasterStatus(reason);
        return;
    }
    if (!isRead) {
        for (int i = 0; i < values.size(); ++i) {
            const int address = start + i;
            m_committed.insert(address, values.at(i));
            for (int row = 0; row < m_table->rowCount(); ++row) {
                const QTableWidgetItem *addrItem = m_table->item(row, kColAddr);
                int rowAddress = 0;
                if (!addrItem || !parseU16(addrItem->text(), &rowAddress) || rowAddress != address)
                    continue;
                const bool blocked = m_table->blockSignals(true);
                writeValuePair(m_table, row, values.at(i));
                if (QTableWidgetItem *hexItem = m_table->item(row, kColHex))
                    hexItem->setBackground(QBrush());
                if (QTableWidgetItem *decItem = m_table->item(row, kColDec))
                    decItem->setBackground(QBrush());
                m_table->blockSignals(blocked);
                break;
            }
        }
        if (!m_session || !m_session->masterBusy())
            setMasterStatus(QStringLiteral("Written"));
        return;
    }

    QMap<int, quint16> dirty;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const QTableWidgetItem *addrItem = m_table->item(row, kColAddr);
        int address = 0;
        int edited = 0;
        if (!addrItem || !rowValue(m_table, row, &edited))
            continue;
        if (!parseU16(addrItem->text(), &address))
            continue;
        if (m_committed.contains(address) && m_committed.value(address) != static_cast<quint16>(edited))
            dirty.insert(address, static_cast<quint16>(edited));
    }

    m_table->blockSignals(true);
    m_table->setRowCount(0);
    for (int i = 0; i < values.size(); ++i) {
        const int address = start + i;
        const quint16 value = values.at(i);
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        auto *addrItem = new QTableWidgetItem(QString::number(address));
        addrItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        m_table->setItem(row, kColAddr, addrItem);
        const bool keepEdit = dirty.contains(address);
        const quint16 shown = keepEdit ? dirty.value(address) : value;
        writeValuePair(m_table, row, shown);
        if (!keepEdit && m_committed.contains(address) && m_committed.value(address) != value) {
            if (QTableWidgetItem *hexItem = m_table->item(row, kColHex))
                hexItem->setBackground(kChanged);
            if (QTableWidgetItem *decItem = m_table->item(row, kColDec))
                decItem->setBackground(kChanged);
        }
        m_table->setItem(row, kColNote, new QTableWidgetItem(m_notes.value(address)));
        if (!keepEdit)
            m_committed.insert(address, value);
    }
    m_table->blockSignals(false);
    setMasterStatus(QString());
}
