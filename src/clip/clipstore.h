// ===== 断点数据存储：Clip(手动/关键词/场景) 列表按视频路径缓存，提供类型名称/颜色与排序去重。
#ifndef CLIPSTORE_H
#define CLIPSTORE_H

#include <QColor>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

// 一个断点：某个视频里值得复习/跳转的时间标记。
// start 为断点时刻(毫秒)；end 为可选覆盖范围终点(end<=start 表示纯时刻点)。
struct Clip
{
    enum Type { Manual = 0, Keyword = 1, Scene = 2, Ai = 3 };

    qint64 start = 0;
    qint64 end = 0; // <= start 表示无范围
    Type type = Manual;
    QString label;
    bool enabled = true;

    bool isRange() const { return end > start; }
    QString typeName() const
    {
        switch (type) {
        case Manual: return QStringLiteral("手动");
        case Keyword: return QStringLiteral("关键词");
        case Scene: return QStringLiteral("场景");
        case Ai: return QStringLiteral("AI");
        }
        return QStringLiteral("手动");
    }
    QColor typeColor() const
    {
        switch (type) {
        case Manual: return QColor(QStringLiteral("#FFD700")); // 金
        case Keyword: return QColor(QStringLiteral("#4FC3F7")); // 蓝
        case Scene: return QColor(QStringLiteral("#FF8A65")); // 橙
        case Ai: return QColor(QStringLiteral("#AB47BC")); // 紫
        }
        return QColor(QStringLiteral("#FFD700"));
    }
};

// HH:MM:SS（断点展示用）
inline QString clipHms(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const qint64 secs = ms / 1000;
    const int h = static_cast<int>(secs / 3600);
    const int m = static_cast<int>((secs % 3600) / 60);
    const int s = static_cast<int>(secs % 60);
    return QStringLiteral("%1:%2:%3")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

// 断点存储单例：按视频路径保存断点列表，跨模块共享。
class ClipStore : public QObject
{
    Q_OBJECT
public:
    static ClipStore &instance();

    bool hasClips(const QString &videoPath) const;
    QVector<Clip> clips(const QString &videoPath) const;

    // 追加若干断点（内部按 start 排序并去重，start 间距<1.5s 只保留第一个）
    void addClips(const QString &videoPath, const QVector<Clip> &clips);
    void addClip(const QString &videoPath, const Clip &clip);

    // 覆盖写入（关键字/场景整段检测后用）
    void setClips(const QString &videoPath, const QVector<Clip> &clips);

    bool removeClipAt(const QString &videoPath, int index);
    void clearClips(const QString &videoPath);
    QStringList paths() const { return m_clips.keys(); }

signals:
    void clipsChanged(const QString &videoPath);

private:
    explicit ClipStore(QObject *parent = nullptr);
    static void normalize(QVector<Clip> &list);

    QMap<QString, QVector<Clip>> m_clips;
};

#endif // CLIPSTORE_H
