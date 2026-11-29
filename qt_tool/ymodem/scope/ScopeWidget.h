#ifndef SCOPEWIDGET_H
#define SCOPEWIDGET_H

#include "ScopeFrame.h"

#include <QColor>
#include <QVector>
#include <QWidget>

class QCPAbstractLegendItem;
class QCPGraph;
class QCPItemRect;
class QCPRange;
class QCustomPlot;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QMouseEvent;
class QPushButton;
class QScrollArea;
class QThread;
class QTimer;
class IoSource;
class ScopeWorker;

/**
 * 示波器页。抽点和最小/最大在工作线程里做。
 * 界面只把当前窗口交给线程，再把线程返回的点画上去。
 */
class ScopeWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ScopeWidget(QWidget *parent = nullptr);
    ~ScopeWidget() override;

    void attach(IoSource *serial, IoSource *network);  // 订阅已经打开的串口和网络，不另开链路

protected:
    void changeEvent(QEvent *event) override;

private:
    struct Channel {
        QColor color;
        bool nameIsDefault = true;
        bool visible = true;
        QCPGraph *graph = nullptr;
        QCPGraph *overview = nullptr;
        QWidget *row = nullptr;
        QPushButton *swatch = nullptr;
        QLineEdit *nameEdit = nullptr;
    };

    enum class BandDrag { None, Move, Left, Right };

    void setupUi();
    void setupPlot();
    void retranslateUi();
    void addChannel();
    void removeLastChannel();
    void setChannelCount(int count);
    void startWorker();
    void showFrame(const ScopeFrame &frame);
    void publishView();
    void scheduleView();
    void resetBuffer();
    void applyXRange(double lower, double upper);
    void onXRangeChanged(const QCPRange &range);
    void onOverviewPress(QMouseEvent *event);
    void onOverviewMove(QMouseEvent *event);
    void onOverviewRelease(QMouseEvent *event);
    void onLegendClick(QCPAbstractLegendItem *item);
    void moveWindow(double lower, double span);
    void stretchWindow(double lower, double upper);
    BandDrag bandHit(const QPoint &pos) const;
    void updateOverviewCursor(const QPoint &pos);
    void updateBand();
    void fitVoltage(QCustomPlot *plot, bool overview);
    void onSetup(int channels, bool bipolar, float fullScale);
    void applyAxisText();
    void updateStatus();
    void updateRunButton();
    void setChannelVisible(int index, bool on);
    void applyChannelColor(int index);
    void applyChannelName(int index);
    int channelIndex(const QObject *object) const;
    double viewSpan() const;

    static constexpr double kHistorySec = 30.0;
    static constexpr double kMinSpan = 0.05;
    static constexpr int kEdgePx = 7;

    QCustomPlot *m_plot = nullptr;
    QCustomPlot *m_overview = nullptr;
    QCPItemRect *m_band = nullptr;

    QPushButton *m_runBtn = nullptr;
    QPushButton *m_clearBtn = nullptr;
    QPushButton *m_liveBtn = nullptr;
    QLabel *m_status = nullptr;
    QScrollArea *m_channelScroll = nullptr;
    QWidget *m_channelBar = nullptr;
    QHBoxLayout *m_channelLayout = nullptr;
    QTimer *m_viewTimer = nullptr;
    QThread *m_thread = nullptr;
    ScopeWorker *m_worker = nullptr;

    QVector<Channel> m_channels;
    double m_latest = 0;
    double m_oldest = 0;
    float m_fullScale = 1;
    bool m_configured = false;
    bool m_bipolar = true;
    bool m_autoY = true;
    bool m_applyingY = false;
    bool m_running = true;
    bool m_follow = true;
    bool m_syncing = false;
    bool m_applyingRange = false;
    BandDrag m_bandDrag = BandDrag::None;
    double m_dragGrab = 0;
    double m_dragAnchor = 0;
};

#endif // SCOPEWIDGET_H
