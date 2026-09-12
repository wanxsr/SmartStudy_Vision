#include "silencestore.h"

#include <algorithm>

SilenceStore &SilenceStore::instance()
{
    static SilenceStore s_store;
    return s_store;
}

SilenceStore::SilenceStore(QObject *parent)
    : QObject(parent)
{
}

bool SilenceStore::hasRanges(const QString &videoPath) const
{
    return !videoPath.isEmpty() && m_ranges.contains(videoPath) && !m_ranges.value(videoPath).isEmpty();
}

QVector<SilenceRange> SilenceStore::ranges(const QString &videoPath) const
{
    return m_ranges.value(videoPath);
}

void SilenceStore::setRanges(const QString &videoPath, const QVector<SilenceRange> &ranges)
{
    QVector<SilenceRange> list;
    for (const SilenceRange &r : ranges) {
        if (r.isValid())
            list << r;
    }
    std::sort(list.begin(), list.end(),
              [](const SilenceRange &a, const SilenceRange &b) { return a.start < b.start; });
    m_ranges.insert(videoPath, list);
    emit silenceChanged(videoPath);
}

void SilenceStore::clearRanges(const QString &videoPath)
{
    if (!m_ranges.contains(videoPath))
        return;
    m_ranges.remove(videoPath);
    emit silenceChanged(videoPath);
}
