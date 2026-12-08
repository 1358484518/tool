#ifndef MODBUSSLAVEPANEL_H
#define MODBUSSLAVEPANEL_H

#include <QMap>
#include <QVector>
#include <QWidget>

class ModbusSession;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSettings;
class QSpinBox;
class QTableWidget;
class QTimer;

/**
 * 从站页。串口和 Modbus TCP 共用。
 * 只配置本机地址、回复延时和模拟寄存器，被读到时由 ModbusSession 回复。
 */
class ModbusSlavePanel : public QWidget
{
    Q_OBJECT
public:
    explicit ModbusSlavePanel(QWidget *parent = nullptr);  // 搭从站工具条和寄存器表

    bool enabled() const;                          // 从站是否启用
    int unitId() const;                            // 本机从站地址
    int delayMs() const;                           // 回复延时，毫秒
    QMap<int, quint16> registers() const;          // 表里能解析的行，后写的地址覆盖前面的

    void load(QSettings &settings);                // 调用方已经进入自己的配置组
    void save(QSettings &settings) const;          // 把启用、地址、延时和寄存器表写回去

public slots:
    void applyWritten(const QMap<int, quint16> &values);  // 被写入后，把十六进制和十进制两列改成新值

signals:
    void configChanged();                          // 启用、地址、延时或表格改了

protected:
    void changeEvent(QEvent *event) override;      // 语言切换时刷新文字

private:
    void retranslateUi();                          // 按当前语言重写本页文字
    void addRow(const QString &address, int value, const QString &note);  // 往表末尾加一行，十六进制和十进制一起填，不发信号
    void addSimulatedRegisters();                  // 从已有最大地址的下一位起，一次加多行
    void deleteRow();                              // 删掉选中行，没选中就删最后一行
    void ensureExamples();                         // 第一次启动且还没有有效行时，放 10 个随机值的寄存器
    void markDuplicateAddresses();                 // 重复地址标红，并在下面写一句
    QString formatAddress(int address) const;      // 地址显示成四位十六进制

    QCheckBox *m_enable = nullptr;
    QLabel *m_addrLabel = nullptr;
    QLabel *m_delayLabel = nullptr;
    QLabel *m_hint = nullptr;                      // 地址重复时的提示
    QSpinBox *m_addr = nullptr;
    QSpinBox *m_delay = nullptr;
    QPushButton *m_addBtn = nullptr;
    QSpinBox *m_addCount = nullptr;        // 点添加时一次补几行
    QPushButton *m_delBtn = nullptr;
    QTableWidget *m_table = nullptr;
};

/**
 * 主站页。和从站分开。读表、改值再写，定时读只刷新这张表。
 */
class ModbusMasterPanel : public QWidget
{
    Q_OBJECT
public:
    explicit ModbusMasterPanel(QWidget *parent = nullptr);  // 搭读取、写入和结果表

    void setSession(ModbusSession *session);       // 读和写交给这条链路的会话
    void setLinkReady(bool ready, const QString &closedHint);  // 链路断开时停掉定时读取
    void load(QSettings &settings);                // 恢复设备地址、种类、起始、数量和间隔
    void save(QSettings &settings) const;          // 把主站这几项写回同一配置组

protected:
    void changeEvent(QEvent *event) override;      // 语言切换时刷新文字

private:
    void retranslateUi();                          // 按当前语言重写本页文字
    void readMaster(bool showLog);                 // 按当前范围读。定时读不改状态行，收发仍显示
    void writeMaster();                            // 把改过的值分组写出去
    void onPoll();                                 // 定时到点，上一帧没完就跳过
    void onMasterDone(bool isRead, bool ok, const QString &reason, int start, const QVector<quint16> &values);  // 填表或写出失败原因
    void showFrame(const QByteArray &adu);         // 表下显示最近一次发出的整帧
    void setMasterStatus(const QString &english);  // 用英文源文显示状态，好走翻译
    bool masterRange(int *start, int *count) const;  // 起始加数量没有超出 65535 才成立

    QLabel *m_deviceLabel = nullptr;
    QLabel *m_startLabel = nullptr;
    QLabel *m_countLabel = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_frame = nullptr;
    QSpinBox *m_device = nullptr;
    QComboBox *m_kind = nullptr;
    QSpinBox *m_start = nullptr;
    QSpinBox *m_count = nullptr;
    QPushButton *m_readBtn = nullptr;
    QPushButton *m_writeBtn = nullptr;
    QCheckBox *m_poll = nullptr;
    QSpinBox *m_pollMs = nullptr;
    QTableWidget *m_table = nullptr;
    QTimer *m_pollTimer = nullptr;
    ModbusSession *m_session = nullptr;
    bool m_linkReady = false;
    bool m_linkKnown = false;
    QString m_closedHint;
    QMap<int, quint16> m_committed;
    QMap<int, QString> m_notes;
};

#endif // MODBUSSLAVEPANEL_H
