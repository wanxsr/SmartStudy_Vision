#include "clipstore.h"

#include <algorithm>

ClipStore &ClipStore::instance()
{
    static ClipStore s_store;
    return s_store;
}

ClipStore::ClipStore(QObject *parent)
    : QObject(parent)
{
}

bool ClipStore::hasClips(const QString &videoPath) const
{
    return !videoPath.isEmpty() && m_clips.contains(videoPath) && !m_clips.value(videoPath).isEmpty();
}

QVector<Clip> ClipStore::clips(const QString &videoPath) const
{
    return m_clips.value(videoPath);
}

void ClipStore::normalize(QVector<Clip> &list)
{
    QVector<Clip> valid;
    valid.reserve(list.size());
    for (const Clip &c : list) {
        if (c.start >= 0)
            valid << c;
    }
    std::sort(valid.begin(), valid.end(),
              [](const Clip &a, const Clip &b) { return a.start < b.start; });

    QVector<Clip> out;
    out.reserve(valid.size());
    for (const Clip &c : valid) {
        if (!out.isEmpty() && c.start - out.constLast().start < 1500)
            continue; // 过近的断点合并，只留第一个
        out << c;
    }
    list = out;
}

void ClipStore::addClip(const QString &videoPath, const Clip &clip)
{
    QVector<Clip> list = m_clips.value(videoPath);
    list << clip;
    normalize(list);
    m_clips.insert(videoPath, list);
    emit clipsChanged(videoPath);
}

void ClipStore::addClips(const QString &videoPath, const QVector<Clip> &clips)
{
    if (clips.isEmpty())
        return;
    QVector<Clip> list = m_clips.value(videoPath);
    list += clips;
    normalize(list);
    m_clips.insert(videoPath, list);
    emit clipsChanged(videoPath);
}

void ClipStore::setClips(const QString &videoPath, const QVector<Clip> &clips)
{
    QVector<Clip> list = clips;
    normalize(list);
    m_clips.insert(videoPath, list);
    emit clipsChanged(videoPath);
}

bool ClipStore::removeClipAt(const QString &videoPath, int index)
{
    if (!m_clips.contains(videoPath))
        return false;
    QVector<Clip> &list = m_clips[videoPath];
    if (index < 0 || index >= list.size())
        return false;
    list.removeAt(index);
    emit clipsChanged(videoPath);
    return true;
}

void ClipStore::clearClips(const QString &videoPath)
{
    if (!m_clips.contains(videoPath))
        return;
    m_clips.remove(videoPath);
    emit clipsChanged(videoPath);
}
