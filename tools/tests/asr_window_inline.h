// GENERATED from src/subtitle/livesubtitlecontroller.cpp — do not edit
#include <QPair>
#include <QVector>
#include <QtGlobal>

qint64 coveredStartAfter(const QVector<QPair<qint64, qint64>> &covered, qint64 pos)
{
    for (const auto &r : covered)
        if (r.first > pos)
            return r.first; // 已排序：首个即最小
    return -1;
}

qint64 nextUncovered(const QVector<QPair<qint64, qint64>> &covered, qint64 fromMs,
                     qint64 durationMs)
{
    qint64 pos = qMax<qint64>(0, fromMs);
    bool moved = true;
    while (moved) {
        moved = false;
        for (const auto &r : covered) {
            if (r.first <= pos && pos < r.second) {
                pos = r.second;
                moved = true;
            }
        }
    }
    if (durationMs > 0 && pos >= durationMs - 1000)
        return -1; // 到片尾
    return pos;
}

qint64 windowLenMs(qint64 start, qint64 endLimitMs, qint64 durationMs, qint64 maxWindowMs)
{
    qint64 len = maxWindowMs;
    if (endLimitMs > start)
        len = qMin(len, endLimitMs - start);
    if (durationMs > 0)
        len = qMin(len, durationMs - start);
    return len; // <=0 = 起点已到片尾，无可识别区间
}
