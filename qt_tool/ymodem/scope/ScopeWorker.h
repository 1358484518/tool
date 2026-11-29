#ifndef SCOPEWORKER_H
#define SCOPEWORKER_H

#include "ScopeFrame.h"

#include <QObject>

class QTimer;

/**
 * 示波器工作线程。解析采集卡协议，把 ADC 计数换成电压，
 * 再按界面给出的时间窗做最小/最大抽点。不要设 parent。
 */
class ScopeWorker : public QObject
{
    Q_OBJECT

public:
    explicit ScopeWorker(QObject *parent = nullptr);

public slots:
    void start();
    void shutdown();
    void feed(const QByteArray &data);                 // 串口或网络来的原始字节
    void setView(double lower, double upper, bool follow);
    void clear();

signals:
    void setupReady(int channels, bool bipolar, float fullScale);
    void frameReady(const ScopeFrame &frame);

private:
    struct Channel {
        float amplitude = 1;
        QVector<float> mins;
        QVector<float> maxs;
        int head = 0;
        int count = 0;
        qint64 origin = 0;
        int fill = 0;
        float accMin = 0;
        float accMax = 0;
    };

    void parse();
    int takeFrame();
    bool takeSetup(const QByteArray &body);
    bool takeData(const QByteArray &body);
    void pushVoltage(int channel, float voltage);
    void render();
    ScopeTrace buildTrace(const Channel &channel, double t0, double t1, int columns) const;
    bool bucketValue(const Channel &channel, qint64 absolute, float *minValue, float *maxValue) const;
    void resetWave();
    void ensureBuckets();
    int bucketCapacity() const;
    double secondsPerBucket() const;
    double latestTime() const;
    double oldestTime() const;

    static constexpr int kBucket = 64;
    static constexpr double kHistorySec = 30.0;
    static constexpr double kMinSpan = 0.05;
    static constexpr int kMaxChannels = 16;
    static constexpr int kMaxSamples = 4096;

    QTimer *m_timer = nullptr;
    QByteArray m_buf;
    QVector<Channel> m_channels;
    int m_bits = 16;
    bool m_bipolar = true;
    double m_dtSec = 0;
    bool m_configured = false;
    bool m_hasSeq = false;
    quint16 m_seq = 0;
    qint64 m_sampleIndex = 0;
    bool m_dirty = false;
    bool m_follow = true;
    double m_viewLower = 0;
    double m_viewUpper = 2;
    double m_span = 2;
};

#endif // SCOPEWORKER_H
