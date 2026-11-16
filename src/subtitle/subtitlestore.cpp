#include "subtitlestore.h"

#include <QFile>

#include <algorithm>

SubtitleStore &SubtitleStore::instance()
{
    static SubtitleStore store;
    return store;
}

namespace {
// 存储按 start 有序是下游一切二分/归并/窗口操作的前提（mergeIntoStore 的注释契约、
// 叠加层"当前句"查找、续识别去重）。乱序输入（劣质 SRT 转换器的产物真实存在）
// 会让这些操作错删错排 → 时间轴错乱。统一在写入入口排序兜底。
void sortCues(QVector<Subtitle::Cue> &cues)
{
    std::sort(cues.begin(), cues.end(),
              [](const Subtitle::Cue &a, const Subtitle::Cue &b) {
                  return a.start != b.start ? a.start < b.start : a.end < b.end;
              });
}
} // namespace

void SubtitleStore::setCues(const QString &videoPath, const QVector<Subtitle::Cue> &cues)
{
    if (cues.isEmpty()) {
        m_store.remove(videoPath);
    } else {
        QVector<Subtitle::Cue> sorted = cues;
        sortCues(sorted);
        m_store.insert(videoPath, sorted);
    }
    emit cuesChanged(videoPath);
}

QVector<Subtitle::Cue> SubtitleStore::cues(const QString &videoPath) const
{
    return m_store.value(videoPath);
}

bool SubtitleStore::hasCues(const QString &videoPath) const
{
    return m_store.contains(videoPath) && !m_store.value(videoPath).isEmpty();
}

void SubtitleStore::removeCues(const QString &videoPath)
{
    m_store.remove(videoPath);
    m_model.remove(videoPath);
    m_complete.remove(videoPath);
    m_recognized.remove(videoPath);
    m_polished.remove(videoPath);
    emit cuesChanged(videoPath);
}

void SubtitleStore::setRecognized(const QString &videoPath, bool recognized)
{
    if (!videoPath.isEmpty())
        m_recognized[videoPath] = recognized;
}

bool SubtitleStore::isRecognized(const QString &videoPath) const
{
    return m_recognized.value(videoPath, false);
}

void SubtitleStore::setComplete(const QString &videoPath, bool complete)
{
    if (!videoPath.isEmpty())
        m_complete[videoPath] = complete;
}

bool SubtitleStore::isComplete(const QString &videoPath) const
{
    return m_complete.value(videoPath, false);
}

void SubtitleStore::setPolished(const QString &videoPath, bool polished)
{
    if (!videoPath.isEmpty())
        m_polished[videoPath] = polished;
}

bool SubtitleStore::isPolished(const QString &videoPath) const
{
    return m_polished.value(videoPath, false);
}

void SubtitleStore::setSubtitleModel(const QString &videoPath, const QString &model)
{
    if (!videoPath.isEmpty())
        m_model[videoPath] = model;
}

QString SubtitleStore::subtitleModel(const QString &videoPath) const
{
    return m_model.value(videoPath);
}

bool SubtitleStore::loadFromSrt(const QString &videoPath, const QString &srtPath)
{
    QFile f(srtPath);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QVector<Subtitle::Cue> cues = Subtitle::parseSrt(f.readAll());
    if (cues.isEmpty())
        return false;
    sortCues(cues); // 乱序 SRT（劣质转换器产物）按时间轴归位
    m_store.insert(videoPath, cues);
    m_complete[videoPath] = true;    // SRT 导入视为完整成稿（无需优化）
    m_recognized[videoPath] = true;
    m_polished[videoPath] = true;    // 人工字幕无需 AI 校对，也不该被自动改写
    emit cuesChanged(videoPath);
    return true;
}

bool SubtitleStore::saveToSrt(const QString &videoPath, const QString &srtPath) const
{
    if (!m_store.contains(videoPath))
        return false;
    QFile f(srtPath);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(Subtitle::toSrt(m_store.value(videoPath)));
    return true;
}
