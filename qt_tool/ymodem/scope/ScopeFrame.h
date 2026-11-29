#ifndef SCOPEFRAME_H
#define SCOPEFRAME_H

#include <QMetaType>
#include <QVector>

// 工作线程抽点之后交给界面的一帧。x/y 已经是要画的点，界面不再算最小最大。
struct ScopeTrace
{
    QVector<double> x;
    QVector<double> y;
};

struct ScopeFrame
{
    QVector<ScopeTrace> curves;
    QVector<ScopeTrace> overview;
    bool hasOverview = false;
    double latest = 0;
    double oldest = 0;
    double viewLower = 0;
    double viewUpper = 0;
    bool follow = true;
};

Q_DECLARE_METATYPE(ScopeTrace)
Q_DECLARE_METATYPE(ScopeFrame)

#endif // SCOPEFRAME_H
