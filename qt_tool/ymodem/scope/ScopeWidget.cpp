#include "ScopeWidget.h"

#include "ScopeWorker.h"
#include "common/IoData.h"
#include "qcustomplot.h"

#include <QColorDialog>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace {

const QColor kPalette[] = {
    QColor(0x1f77b4),
    QColor(0xff7f0e),
    QColor(0x2ca02c),
    QColor(0xd62728),
    QColor(0x9467bd),
    QColor(0x8c564b),
    QColor(0xe377c2),
    QColor(0x17becf),
};

QColor bandBrush()
{
    QColor color(0x1f77b4);
    color.setAlpha(48);
    return color;
}

QString swatchStyle(const QColor &color)
{
    return QStringLiteral(
               "QPushButton { background: %1; border: 1px solid #8a8a8a;"
               " min-width: 16px; max-width: 16px; min-height: 16px; max-height: 16px; }"
               "QPushButton:hover { border: 1px solid #333333; }")
        .arg(color.name());
}

} // namespace

ScopeWidget::ScopeWidget(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
    retranslateUi();
    startWorker();
}

ScopeWidget::~ScopeWidget()
{
    if (!m_worker)
        return;
    ScopeWorker *worker = m_worker;
    m_worker = nullptr;
    disconnect(worker, nullptr, this, nullptr);
    if (m_thread && m_thread->isRunning() && worker->thread() == m_thread) {
        QMetaObject::invokeMethod(worker, [worker]() {
            worker->shutdown();
            delete worker;
        }, Qt::BlockingQueuedConnection);
        m_thread->quit();
        m_thread->wait(5000);
    } else {
        delete worker;
    }
}

void ScopeWidget::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}

void ScopeWidget::setChannelCount(int count)
{
    if (count < 0)
        count = 0;
    while (m_channels.size() < count)
        addChannel();
    while (m_channels.size() > count)
        removeLastChannel();
    if (m_worker) {
        QMetaObject::invokeMethod(m_worker, "setChannelCount", Qt::QueuedConnection,
                                  Q_ARG(int, m_channels.size()));
    }
}

void ScopeWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    auto *toolbar = new QHBoxLayout;
    toolbar->setSpacing(6);
    m_runBtn = new QPushButton(this);
    m_clearBtn = new QPushButton(this);
    m_liveBtn = new QPushButton(this);
    m_status = new QLabel(this);
    toolbar->addWidget(m_runBtn);
    toolbar->addWidget(m_clearBtn);
    toolbar->addWidget(m_liveBtn);
    toolbar->addStretch();
    toolbar->addWidget(m_status);
    root->addLayout(toolbar);

    setupPlot();
    root->addWidget(m_plot, 1);
    root->addWidget(m_overview);

    m_channelScroll = new QScrollArea(this);
    m_channelScroll->setFrameShape(QFrame::NoFrame);
    m_channelScroll->setWidgetResizable(true);
    m_channelScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_channelScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_channelScroll->setFixedHeight(42);
    m_channelBar = new QWidget;
    m_channelLayout = new QHBoxLayout(m_channelBar);
    m_channelLayout->setContentsMargins(0, 0, 0, 0);
    m_channelLayout->setSpacing(10);
    m_channelLayout->addStretch();
    m_channelScroll->setWidget(m_channelBar);
    root->addWidget(m_channelScroll);

    m_viewTimer = new QTimer(this);
    m_viewTimer->setSingleShot(true);
    connect(m_viewTimer, &QTimer::timeout, this, &ScopeWidget::publishView);
    connect(m_runBtn, &QPushButton::clicked, this, [this]() {
        m_running = !m_running;
        m_follow = m_running;
        publishView();
        updateRunButton();
        updateStatus();
    });
    connect(m_clearBtn, &QPushButton::clicked, this, &ScopeWidget::resetBuffer);
    connect(m_liveBtn, &QPushButton::clicked, this, [this]() {
        m_follow = true;
        m_autoY = true;
        publishView();
        updateStatus();
    });
}

void ScopeWidget::setupPlot()
{
    const QPen gridPen(QColor(226, 226, 226));
    const QPen zeroPen(QColor(190, 190, 190));
    QFont tickFont = font();
    tickFont.setPointSize(8);

    m_plot = new QCustomPlot(this);
    m_plot->setBackground(QColor(248, 248, 248));
    m_plot->setPlottingHints(QCP::phFastPolylines | QCP::phCacheLabels);
    m_plot->setInteractions(QCP::iRangeDrag | QCP::iRangeZoom);
    m_plot->axisRect()->setBackground(Qt::white);
    m_plot->axisRect()->setRangeDrag(Qt::Horizontal | Qt::Vertical);
    m_plot->axisRect()->setRangeZoom(Qt::Horizontal);
    m_plot->xAxis->setTickLabelFont(tickFont);
    m_plot->yAxis->setTickLabelFont(tickFont);
    m_plot->yAxis->setRange(-1, 1);
    m_plot->xAxis->setRange(0, 2);
    m_plot->xAxis->setNumberFormat(QStringLiteral("f"));
    m_plot->xAxis->setNumberPrecision(3);
    m_plot->yAxis->setNumberFormat(QStringLiteral("f"));
    m_plot->yAxis->setNumberPrecision(2);
    m_plot->xAxis->grid()->setPen(gridPen);
    m_plot->yAxis->grid()->setPen(gridPen);
    m_plot->yAxis->grid()->setZeroLinePen(zeroPen);
    m_plot->xAxis2->setVisible(true);
    m_plot->yAxis2->setVisible(true);
    m_plot->xAxis2->setTicks(false);
    m_plot->yAxis2->setTicks(false);
    m_plot->xAxis2->setTickLabels(false);
    m_plot->yAxis2->setTickLabels(false);
    connect(m_plot->xAxis, QOverload<const QCPRange &>::of(&QCPAxis::rangeChanged),
            m_plot->xAxis2, QOverload<const QCPRange &>::of(&QCPAxis::setRange));
    connect(m_plot->yAxis, QOverload<const QCPRange &>::of(&QCPAxis::rangeChanged),
            m_plot->yAxis2, QOverload<const QCPRange &>::of(&QCPAxis::setRange));
    connect(m_plot->yAxis, QOverload<const QCPRange &>::of(&QCPAxis::rangeChanged),
            this, [this](const QCPRange &) {
                if (!m_applyingY)
                    m_autoY = false;
            });

    m_plot->legend->setVisible(true);
    m_plot->legend->setFont(tickFont);
    m_plot->legend->setBrush(QColor(255, 255, 255, 230));
    m_plot->legend->setBorderPen(QPen(QColor(190, 190, 190)));
    m_plot->legend->setIconSize(14, 8);
    m_plot->axisRect()->insetLayout()->setInsetAlignment(0, Qt::AlignTop | Qt::AlignRight);
    connect(m_plot, &QCustomPlot::legendClick, this,
            [this](QCPLegend *, QCPAbstractLegendItem *item, QMouseEvent *) {
                onLegendClick(item);
            });
    connect(m_plot->xAxis, QOverload<const QCPRange &>::of(&QCPAxis::rangeChanged),
            this, &ScopeWidget::onXRangeChanged);

    m_overview = new QCustomPlot(this);
    m_overview->setMinimumHeight(64);
    m_overview->setMaximumHeight(78);
    m_overview->setBackground(QColor(248, 248, 248));
    m_overview->setPlottingHints(QCP::phFastPolylines | QCP::phCacheLabels);
    m_overview->setInteractions(QCP::Interactions());
    m_overview->axisRect()->setBackground(Qt::white);
    m_overview->axisRect()->setRangeDrag(Qt::Orientations());
    m_overview->axisRect()->setRangeZoom(Qt::Orientations());
    m_overview->legend->setVisible(false);
    m_overview->xAxis->setTickLabelFont(tickFont);
    m_overview->yAxis->setRange(-1.6, 1.6);
    m_overview->yAxis->setTicks(false);
    m_overview->yAxis->setTickLabels(false);
    m_overview->xAxis2->setVisible(false);
    m_overview->yAxis2->setVisible(false);
    m_overview->xAxis->grid()->setPen(gridPen);

    m_band = new QCPItemRect(m_overview);
    m_band->setClipToAxisRect(true);
    m_band->topLeft->setAxes(m_overview->xAxis, m_overview->yAxis);
    m_band->bottomRight->setAxes(m_overview->xAxis, m_overview->yAxis);
    m_band->topLeft->setType(QCPItemPosition::ptPlotCoords);
    m_band->bottomRight->setType(QCPItemPosition::ptPlotCoords);
    m_band->setPen(QPen(QColor(0x1f77b4)));
    m_band->setBrush(bandBrush());
    m_band->setLayer(QStringLiteral("overlay"));

    connect(m_overview, &QCustomPlot::mousePress, this, &ScopeWidget::onOverviewPress);
    connect(m_overview, &QCustomPlot::mouseMove, this, &ScopeWidget::onOverviewMove);
    connect(m_overview, &QCustomPlot::mouseRelease, this, &ScopeWidget::onOverviewRelease);
}

void ScopeWidget::retranslateUi()
{
    updateRunButton();
    m_clearBtn->setText(tr("Clear"));
    m_liveBtn->setText(tr("Live"));
    applyAxisText();
    for (int i = 0; i < m_channels.size(); ++i) {
        if (!m_channels[i].nameIsDefault)
            continue;
        m_channels[i].nameEdit->setText(tr("CH%1").arg(i + 1));
        applyChannelName(i);
    }
    updateStatus();
}

void ScopeWidget::addChannel()
{
    const int index = m_channels.size();
    Channel channel;
    channel.color = kPalette[index % int(sizeof(kPalette) / sizeof(kPalette[0]))];
    channel.row = new QWidget(m_channelBar);
    auto *row = new QHBoxLayout(channel.row);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    channel.swatch = new QPushButton(channel.row);
    channel.swatch->setFlat(true);
    channel.swatch->setCursor(Qt::PointingHandCursor);
    channel.nameEdit = new QLineEdit(channel.row);
    channel.nameEdit->setFixedWidth(72);
    channel.nameEdit->setText(tr("CH%1").arg(index + 1));
    row->addWidget(channel.swatch);
    row->addWidget(channel.nameEdit);
    m_channelLayout->insertWidget(m_channelLayout->count() - 1, channel.row);

    channel.graph = m_plot->addGraph();
    channel.graph->setAdaptiveSampling(true);
    channel.graph->setName(channel.nameEdit->text());
    channel.overview = m_overview->addGraph();
    channel.overview->setAdaptiveSampling(true);
    m_channels.append(channel);
    applyChannelColor(index);

    connect(channel.swatch, &QPushButton::clicked, this, [this]() {
        const int found = channelIndex(sender());
        if (found < 0)
            return;
        const QColor color = QColorDialog::getColor(m_channels[found].color, this, tr("Channel Color"));
        if (!color.isValid())
            return;
        m_channels[found].color = color;
        applyChannelColor(found);
        m_plot->replot();
        m_overview->replot();
    });
    connect(channel.nameEdit, &QLineEdit::textEdited, this, [this](const QString &) {
        const int found = channelIndex(sender());
        if (found < 0)
            return;
        m_channels[found].nameIsDefault = false;
        applyChannelName(found);
    });
}

void ScopeWidget::removeLastChannel()
{
    if (m_channels.isEmpty())
        return;
    Channel channel = m_channels.takeLast();
    if (channel.graph)
        m_plot->removeGraph(channel.graph);
    if (channel.overview)
        m_overview->removeGraph(channel.overview);
    delete channel.row;
}

void ScopeWidget::startWorker()
{
    qRegisterMetaType<ScopeFrame>("ScopeFrame");
    m_thread = new QThread(this);
    m_worker = new ScopeWorker;
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::started, m_worker, &ScopeWorker::start);
    connect(m_worker, &ScopeWorker::frameReady, this, &ScopeWidget::showFrame);
    connect(m_worker, &ScopeWorker::setupReady, this, &ScopeWidget::onSetup);
    m_thread->start();
    QMetaObject::invokeMethod(m_worker, "setView", Qt::QueuedConnection,
                              Q_ARG(double, 0.0), Q_ARG(double, 2.0), Q_ARG(bool, true));
}

void ScopeWidget::showFrame(const ScopeFrame &frame)
{
    m_latest = frame.latest;
    m_oldest = frame.oldest;
    const int curveCount = qMin(m_channels.size(), frame.curves.size());
    for (int i = 0; i < curveCount; ++i)
        m_channels[i].graph->setData(frame.curves[i].x, frame.curves[i].y, true);
    if (frame.hasOverview) {
        const int overviewCount = qMin(m_channels.size(), frame.overview.size());
        for (int i = 0; i < overviewCount; ++i)
            m_channels[i].overview->setData(frame.overview[i].x, frame.overview[i].y, true);
    }
    // 跟随最新时用线程给出的窗口。拖动中不要把用户正在看的范围盖掉。
    if (frame.follow && m_bandDrag == BandDrag::None)
        applyXRange(frame.viewLower, frame.viewUpper);
    fitVoltage(m_plot, false);
    fitVoltage(m_overview, true);
    updateBand();
    updateStatus();
    m_plot->replot(QCustomPlot::rpQueuedReplot);
    m_overview->replot(QCustomPlot::rpQueuedReplot);
}

void ScopeWidget::scheduleView()
{
    if (!m_viewTimer || m_viewTimer->isActive())
        return;
    m_viewTimer->start(16);
}

void ScopeWidget::publishView()
{
    if (!m_worker || !m_plot)
        return;
    QMetaObject::invokeMethod(m_worker, "setView", Qt::QueuedConnection,
                              Q_ARG(double, m_plot->xAxis->range().lower),
                              Q_ARG(double, m_plot->xAxis->range().upper),
                              Q_ARG(bool, m_follow && m_bandDrag == BandDrag::None));
}

void ScopeWidget::resetBuffer()
{
    m_follow = true;
    m_autoY = true;
    const double span = qMax(kMinSpan, viewSpan());
    applyXRange(-span, 0.0);
    for (int ch = 0; ch < m_channels.size(); ++ch) {
        m_channels[ch].graph->data()->clear();
        m_channels[ch].overview->data()->clear();
    }
    if (m_worker)
        QMetaObject::invokeMethod(m_worker, "clear", Qt::QueuedConnection);
    updateStatus();
    m_plot->replot();
    m_overview->replot();
}

void ScopeWidget::applyXRange(double lower, double upper)
{
    if (upper - lower < kMinSpan)
        upper = lower + kMinSpan;
    if (upper - lower > kHistorySec) {
        const double mid = (lower + upper) / 2.0;
        lower = mid - kHistorySec / 2.0;
        upper = mid + kHistorySec / 2.0;
    }
    m_applyingRange = true;
    m_plot->xAxis->setRange(lower, upper);
    m_applyingRange = false;
}

void ScopeWidget::onXRangeChanged(const QCPRange &range)
{
    if (m_syncing)
        return;
    m_syncing = true;
    QCPRange next = range;
    if (next.size() < kMinSpan)
        next.upper = next.lower + kMinSpan;
    if (next.size() > kHistorySec)
        next.lower = next.upper - kHistorySec;
    if (!m_applyingRange && m_latest > 0) {
        const double latest = m_latest;
        const double oldest = m_oldest;
        if (next.upper > latest) {
            const double shift = next.upper - latest;
            next.lower -= shift;
            next.upper = latest;
        }
        if (next.lower < oldest) {
            const double shift = oldest - next.lower;
            next.lower = oldest;
            next.upper += shift;
            if (next.upper > latest)
                next.upper = latest;
        }
        m_follow = std::abs(next.upper - latest) < 0.05;
        updateStatus();
        scheduleView();
    }
    if (next.lower != range.lower || next.upper != range.upper)
        m_plot->xAxis->setRange(next);
    m_syncing = false;
    updateBand();
}

void ScopeWidget::onOverviewPress(QMouseEvent *event)
{
    if (m_overview->axisRectAt(event->pos()) != m_overview->axisRect())
        return;
    const double x = m_overview->xAxis->pixelToCoord(event->pos().x());
    const QCPRange view = m_plot->xAxis->range();
    m_bandDrag = bandHit(event->pos());
    if (m_bandDrag == BandDrag::None)
        m_bandDrag = BandDrag::Move;
    if (m_bandDrag == BandDrag::Left)
        m_dragAnchor = view.upper;
    else if (m_bandDrag == BandDrag::Right)
        m_dragAnchor = view.lower;
    else
        m_dragGrab = (x >= view.lower && x <= view.upper) ? (x - view.lower) : view.size() / 2.0;

    if (m_bandDrag == BandDrag::Move)
        moveWindow(x - m_dragGrab, view.size());
    else if (m_bandDrag == BandDrag::Left)
        stretchWindow(x, m_dragAnchor);
    else
        stretchWindow(m_dragAnchor, x);
    updateOverviewCursor(event->pos());
    m_overview->replot(QCustomPlot::rpImmediateRefresh);
    scheduleView();
}

void ScopeWidget::onOverviewMove(QMouseEvent *event)
{
    if (m_bandDrag == BandDrag::None) {
        updateOverviewCursor(event->pos());
        return;
    }
    const double x = m_overview->xAxis->pixelToCoord(event->pos().x());
    if (m_bandDrag == BandDrag::Move)
        moveWindow(x - m_dragGrab, m_plot->xAxis->range().size());
    else if (m_bandDrag == BandDrag::Left)
        stretchWindow(x, m_dragAnchor);
    else
        stretchWindow(m_dragAnchor, x);
    m_overview->replot(QCustomPlot::rpImmediateRefresh);
    scheduleView();
}

void ScopeWidget::onOverviewRelease(QMouseEvent *event)
{
    m_bandDrag = BandDrag::None;
    updateBand();
    updateStatus();
    updateOverviewCursor(event->pos());
    scheduleView();
    m_overview->replot();
}

void ScopeWidget::onLegendClick(QCPAbstractLegendItem *item)
{
    auto *legendItem = qobject_cast<QCPPlottableLegendItem *>(item);
    if (!legendItem)
        return;
    for (int i = 0; i < m_channels.size(); ++i) {
        if (m_channels[i].graph != legendItem->plottable())
            continue;
        setChannelVisible(i, !m_channels[i].visible);
        m_plot->replot();
        m_overview->replot();
        return;
    }
}

void ScopeWidget::moveWindow(double lower, double span)
{
    span = qBound(kMinSpan, span, kHistorySec);
    const double latest = m_latest;
    const double oldest = m_oldest;
    double maxLower = latest - span;
    if (maxLower < oldest)
        maxLower = oldest;
    if (lower < oldest)
        lower = oldest;
    if (lower > maxLower)
        lower = maxLower;
    applyXRange(lower, lower + span);
    m_follow = std::abs((lower + span) - latest) < 0.05;
    scheduleView();
}

void ScopeWidget::stretchWindow(double lower, double upper)
{
    if (upper < lower)
        std::swap(lower, upper);
    const double latest = m_latest;
    const double oldest = m_oldest;
    if (m_latest > 0) {
        if (lower < oldest)
            lower = oldest;
        if (upper > latest)
            upper = latest;
    }
    if (upper - lower < kMinSpan)
        upper = lower + kMinSpan;
    if (upper - lower > kHistorySec)
        upper = lower + kHistorySec;
    applyXRange(lower, upper);
    m_follow = std::abs(upper - latest) < 0.05;
    scheduleView();
}

ScopeWidget::BandDrag ScopeWidget::bandHit(const QPoint &pos) const
{
    if (!m_overview || m_overview->axisRectAt(pos) != m_overview->axisRect())
        return BandDrag::None;
    const QCPRange view = m_plot->xAxis->range();
    const int left = qRound(m_overview->xAxis->coordToPixel(view.lower));
    const int right = qRound(m_overview->xAxis->coordToPixel(view.upper));
    if (qAbs(pos.x() - left) <= kEdgePx)
        return BandDrag::Left;
    if (qAbs(pos.x() - right) <= kEdgePx)
        return BandDrag::Right;
    if (pos.x() > left && pos.x() < right)
        return BandDrag::Move;
    return BandDrag::None;
}

void ScopeWidget::updateOverviewCursor(const QPoint &pos)
{
    const BandDrag hit = m_bandDrag == BandDrag::None ? bandHit(pos) : m_bandDrag;
    if (hit == BandDrag::Left || hit == BandDrag::Right)
        m_overview->setCursor(Qt::SplitHCursor);
    else if (hit == BandDrag::Move)
        m_overview->setCursor(Qt::SizeHorCursor);
    else
        m_overview->unsetCursor();
}

void ScopeWidget::updateBand()
{
    if (!m_band || !m_overview)
        return;
    const QCPRange view = m_plot->xAxis->range();
    const QCPRange y = m_overview->yAxis->range();
    m_band->topLeft->setCoords(view.lower, y.upper);
    m_band->bottomRight->setCoords(view.upper, y.lower);
    // 拖动过程中改概览坐标轴，鼠标下的时间会跟着漂，滑条就发顿。
    if (m_bandDrag != BandDrag::None)
        return;
    const double left = qMin(m_oldest, view.lower);
    const double right = qMax(m_latest, view.upper);
    const double pad = qMax(0.0, view.size() - (right - left));
    m_overview->xAxis->setRange(left, right + pad);
}


void ScopeWidget::fitVoltage(QCustomPlot *plot, bool overview)
{
    if (!plot || (!overview && !m_autoY))
        return;
    double lo = 0;
    double hi = 0;
    bool any = false;
    const int count = plot->graphCount();
    for (int i = 0; i < count; ++i) {
        QCPGraph *graph = plot->graph(i);
        if (!graph || !graph->visible())
            continue;
        const auto data = graph->data();
        if (!data || data->isEmpty())
            continue;
        for (auto it = data->constBegin(); it != data->constEnd(); ++it) {
            const double v = it->value;
            if (!any || v < lo)
                lo = v;
            if (!any || v > hi)
                hi = v;
            any = true;
        }
    }
    if (!any) {
        if (overview || !m_configured)
            return;
        const double top = m_fullScale > 0 ? m_fullScale : 1;
        lo = m_bipolar ? -top : 0;
        hi = top;
    }
    double span = hi - lo;
    const double floorSpan = m_fullScale > 0 ? m_fullScale * 0.05 : 0.05;
    if (span < floorSpan) {
        const double mid = (lo + hi) / 2.0;
        lo = mid - floorSpan / 2.0;
        hi = mid + floorSpan / 2.0;
        span = floorSpan;
    }
    const double pad = span * 0.12;
    m_applyingY = true;
    plot->yAxis->setRange(lo - pad, hi + pad);
    m_applyingY = false;
}

void ScopeWidget::updateStatus()
{
    if (!m_configured) {
        m_status->setText(tr("Waiting for setup"));
        return;
    }
    const QString scale = m_bipolar
        ? tr("±%1 V").arg(double(m_fullScale), 0, 'f', 2)
        : tr("0–%1 V").arg(double(m_fullScale), 0, 'f', 2);
    m_status->setText(tr("%1 ch   %2   %3 s   %4")
                          .arg(m_channels.size())
                          .arg(scale)
                          .arg(m_latest, 0, 'f', 3)
                          .arg(m_follow ? tr("Follow") : tr("Review")));
}

void ScopeWidget::applyAxisText()
{
    if (!m_plot)
        return;
    m_plot->xAxis->setLabel(tr("Time (s)"));
    m_plot->yAxis->setLabel(tr("Voltage (V)"));
    m_overview->xAxis->setLabel(tr("Time (s)"));
}

void ScopeWidget::onSetup(int channels, bool bipolar, float fullScale)
{
    m_configured = true;
    m_bipolar = bipolar;
    m_fullScale = fullScale > 0 ? fullScale : 1;
    setChannelCount(channels);
    const double top = m_fullScale;
    const double bottom = bipolar ? -top : 0;
    m_plot->yAxis->setRange(bottom, top);
    m_overview->yAxis->setRange(bottom, top);
    m_autoY = true;
    applyAxisText();
    updateStatus();
}

void ScopeWidget::attach(IoSource *serial, IoSource *network)
{
    auto bind = [this](IoSource *source) {
        if (!source)
            return;
        connect(source, &IoSource::ioDataReceived, this, [this](const IoPacket &packet) {
            if (!m_worker || packet.data.isEmpty())
                return;
            QMetaObject::invokeMethod(m_worker, "feed", Qt::QueuedConnection,
                                      Q_ARG(QByteArray, packet.data));
        });
    };
    bind(serial);
    bind(network);
}

void ScopeWidget::updateRunButton()
{
    m_runBtn->setText(m_running ? tr("Pause") : tr("Run"));
}

void ScopeWidget::setChannelVisible(int index, bool on)
{
    if (index < 0 || index >= m_channels.size())
        return;
    Channel &channel = m_channels[index];
    channel.visible = on;
    if (channel.graph)
        channel.graph->setVisible(on);
    if (channel.overview)
        channel.overview->setVisible(on);
    if (channel.graph) {
        if (QCPPlottableLegendItem *item = m_plot->legend->itemWithPlottable(channel.graph))
            item->setTextColor(on ? QColor(40, 40, 40) : QColor(170, 170, 170));
    }
}

void ScopeWidget::applyChannelColor(int index)
{
    if (index < 0 || index >= m_channels.size())
        return;
    Channel &channel = m_channels[index];
    if (channel.graph) {
        QPen pen(channel.color, 1);
        pen.setCosmetic(true);
        channel.graph->setPen(pen);
    }
    if (channel.overview) {
        QPen overviewPen(channel.color, 1);
        overviewPen.setCosmetic(true);
        channel.overview->setPen(overviewPen);
    }
    if (channel.swatch)
        channel.swatch->setStyleSheet(swatchStyle(channel.color));
}

void ScopeWidget::applyChannelName(int index)
{
    if (index < 0 || index >= m_channels.size() || !m_channels[index].graph)
        return;
    m_channels[index].graph->setName(m_channels[index].nameEdit->text());
    if (m_plot)
        m_plot->replot(QCustomPlot::rpQueuedReplot);
}

int ScopeWidget::channelIndex(const QObject *object) const
{
    for (int i = 0; i < m_channels.size(); ++i) {
        if (m_channels[i].swatch == object || m_channels[i].nameEdit == object)
            return i;
    }
    return -1;
}

double ScopeWidget::viewSpan() const
{
    if (!m_plot)
        return 2.0;
    const double span = m_plot->xAxis->range().size();
    return span >= kMinSpan ? span : 2.0;
}

