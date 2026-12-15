#ifndef ASSISTCHANNEL_H
#define ASSISTCHANNEL_H

#include <QObject>
#include <QByteArray>
#include <QString>

class FastTextView;
class QFile;
class QTimer;

/**
 * 串口页和网络页共用的收发处理。
 * 页面只把勾选、发送文本和收到的字节用信号送进来。
 * 十六进制、行尾、CRC、暂停、显示发送和自动保存都在这里做。
 * 编好的字节用 bytesReady 交回页面，页面自己走串口或网络。
 */
class AssistChannel : public QObject
{
    Q_OBJECT
public:
    explicit AssistChannel(FastTextView *view, QObject *parent = nullptr);  // 绑到这一页的接收窗口。文本发送用系统编码
    ~AssistChannel() override;  // 把还没落盘的自动保存写出去

public slots:
    void setHexSend(bool on);             // 发送框按十六进制解释
    void setLineEnding(int ending);       // 0 无，1 CR，2 LF，3 CRLF。只对文本发送有效
    void setAddCrc(bool on);              // 组包后再加 Modbus CRC16
    void setShowSend(bool on);            // 关掉后发送仍会交回页面，只是不画
    void setShowTimestamp(bool on);       // 勾选后每包时间前换行，并在窗口显示时间
    void setPaused(bool on);              // 暂停只停画面，接收仍自动保存
    void setFollowBottom(bool on);        // 新记录是否贴着窗口底部
    void setShowDirection(bool on);       // 接收记录前加 [RX]。发送始终带 [TX]
    void setShowAddress(bool on);         // 记录前加 [ip:port]，串口不打开
    void setAutoSave(bool enabled, const QString &path);  // 打开接收自动保存。攒一批再落盘，串口和网络一样
    void submitText(const QString &text, const QString &peer, quint16 port);   // 按当前发送设置组包，再交回页面并上屏
    void submitBytes(const QByteArray &data, const QString &peer, quint16 port);  // 已经是字节，例如 Modbus，不再做十六进制和行尾
    void receive(const QByteArray &data, const QString &peer, quint16 port);  // 收到的原始字节：计数由页面做，这里负责上屏和保存
    void showSent(const QByteArray &data);  // 已经发出的字节只上屏。不组包，也不再交回页面

signals:
    void bytesReady(const QByteArray &data, const QString &peer, quint16 port);  // 可以发出去的字节，目的地址原样带回
    void autoSaveFailed(const QString &path);  // 文件打不开，页面取消勾选并提示

private:
    QString prefixFor(bool isSend, const QString &peer, quint16 port) const;  // 按方向和地址拼窗口前缀
    void deliver(const QByteArray &data, const QString &peer, quint16 port);  // 非空才交回页面，并按显示发送上屏
    bool breakBeforeRecord() const;                // 这些勾选打开时，每包时间前先换行
    void saveReceive(const QByteArray &data);  // 按和串口相同的时间戳格式追加接收
    bool openFile();                           // 按当前路径追加打开，失败则发出 autoSaveFailed
    void closeFile();                          // 关掉并释放自动保存文件
    void flushFile();                          // 把缓冲写进磁盘

    FastTextView *m_view = nullptr;   // 这一页的接收窗口，不负责删除
    QFile *m_file = nullptr;          // 自动保存文件
    QTimer *m_flushTimer = nullptr;   // 串口侧攒 200 毫秒再落盘
    QString m_path;                   // 当前自动保存路径
    bool m_local8Bit = true;          // 文本发送用系统编码
    bool m_hexSend = false;           // 十六进制发送
    bool m_addCrc = false;            // 追加 Modbus CRC16
    bool m_showSend = true;           // 显示发送
    bool m_showTimestamp = false;     // 时间显示。打开后每包另起一行
    bool m_paused = false;            // 暂停显示
    bool m_followBottom = true;       // 自动滚到底
    bool m_showDirection = false;     // 接收加 [RX]
    bool m_showAddress = false;       // 加对端地址
    bool m_autoSave = false;          // 接收自动保存开着
    int m_lineEnding = 0;             // 文本行尾，取值同发送设置
    int m_pending = 0;                // 距上次 flush 又写入的字节数
};

#endif // ASSISTCHANNEL_H
