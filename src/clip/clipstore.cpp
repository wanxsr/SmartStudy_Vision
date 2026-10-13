#include "clipstore.h"

#include "historystore.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <algorithm>

namespace {

QJsonObject clipToJson(const Clip &c)
{
    QJsonObject o;
    o.insert(QStringLiteral("s"), static_cast<double>(c.start));
    o.insert(QStringLiteral("e"), static_cast<double>(c.end));
    o.insert(QStringLiteral("t"), static_cast<int>(c.type));
    o.insert(QStringLiteral("l"), c.label);
    o.insert(QStringLiteral("en"), c.enabled);
    return o;
}

Clip clipFromJson(const QJsonObject &o)
{
    Clip c;
    c.start = static_cast<qint64>(o.value(QStringLiteral("s")).toDouble());
    c.end = static_cast<qint64>(o.value(QStringLiteral("e")).toDouble());
    c.type = static_cast<Clip::Type>(o.value(QStringLiteral("t")).toInt());
    c.label = o.value(QStringLiteral("l")).toString();
    c.enabled = o.value(QStringLiteral("en")).toBool(true);
    return c;
}

} // namespace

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
        // 手动断点是用户的显式选择，永远保留：此前"过近只留第一个"会把落在生成断点
        // 之后 1.5s 内的手动断点悄悄吃掉。
        if (c.type == Clip::Manual) {
            out << c;
            continue;
        }
        // 生成断点（关键词/段落/AI）彼此、或与已有断点（含手动）过近时不再重复添加
        if (!out.isEmpty() && c.start - out.constLast().start < 1500)
            continue;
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
    persist(videoPath);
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
    persist(videoPath);
    emit clipsChanged(videoPath);
}

void ClipStore::replaceGenerated(const QString &videoPath, const QVector<Clip> &clips,
                                 Clip::Type type)
{
    if (videoPath.isEmpty())
        return;
    QVector<Clip> list = m_clips.value(videoPath);
    for (int i = list.size() - 1; i >= 0; --i)
        if (list.at(i).type == type)
            list.removeAt(i);
    list += clips;
    normalize(list);
    m_clips.insert(videoPath, list);
    persist(videoPath);
    emit clipsChanged(videoPath);
}

void ClipStore::setClips(const QString &videoPath, const QVector<Clip> &clips)
{
    QVector<Clip> list = clips;
    normalize(list);
    m_clips.insert(videoPath, list);
    persist(videoPath);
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
    persist(videoPath);
    emit clipsChanged(videoPath);
    return true;
}

void ClipStore::clearClips(const QString &videoPath)
{
    if (!m_clips.contains(videoPath))
        return;
    m_clips.remove(videoPath);
    persist(videoPath);
    emit clipsChanged(videoPath);
}

void ClipStore::loadClips(const QString &videoPath)
{
    if (videoPath.isEmpty() || m_clips.contains(videoPath))
        return; // 内存里已有（本会话已改过/已加载）
    const QString json = HistoryStore::instance().clipsJsonFor(videoPath);
    if (json.isEmpty())
        return;
    QVector<Clip> list;
    const QJsonArray arr = QJsonDocument::fromJson(json.toUtf8()).array();
    for (const QJsonValue &v : arr)
        if (v.isObject())
            list << clipFromJson(v.toObject());
    normalize(list);
    if (!list.isEmpty())
        m_clips.insert(videoPath, list);
}

void ClipStore::persist(const QString &videoPath)
{
    if (videoPath.isEmpty())
        return;
    const QVector<Clip> list = m_clips.value(videoPath);
    if (list.isEmpty()) {
        HistoryStore::instance().removeClips(videoPath);
        return;
    }
    QJsonArray arr;
    for (const Clip &c : list)
        arr.append(clipToJson(c));
    HistoryStore::instance().setClips(
        videoPath, QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
}
