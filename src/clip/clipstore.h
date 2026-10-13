// ===== 断点数据存储：Clip(手动/关键词/场景) 列表按视频路径缓存，提供类型名称/颜色与排序去重。
#ifndef CLIPSTORE_H
#define CLIPSTORE_H

#include <QColor>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include "mediautils.h" // clipHms 的实现来源（HH:MM:SS 统一口径）
#include "theme.h" // typeColor 默认金等语义色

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
    // 是否作为「结合断点画面」的抓帧来源：人工断点与 AI 断点有实义，
    // 关键词/场景是自动检测出的成片噪声（一个视频动辄几十个），不进画面
    bool isFrameSource() const { return type == Manual || type == Ai; }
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
        case Manual: return Theme::colorGold(); // 金（默认标记色）
        case Keyword: return QColor(QStringLiteral("#4FC3F7")); // 蓝
        case Scene: return QColor(QStringLiteral("#FF8A65")); // 橙
        case Ai: return QColor(QStringLiteral("#AB47BC")); // 紫
        }
        return Theme::colorGold();
    }
};

// HH:MM:SS（断点展示用）：实现收敛在公共层 MediaUtils，这里保留旧名兼容既有调用
inline QString clipHms(qint64 ms)
{
    return MediaUtils::formatHms(ms);
}

// 断点展示色统一规则：断点管理面板的类型列与播放器进度条标记共用，
// 保证两处颜色重合——手动断点用设置里的颜色（AppSettings::clipMarkerColor，可调），
// 其余类型（关键词/场景/AI）用固定类型色。manualColor 由调用方传入（clipstore 不依赖设置层）。
inline QColor clipDisplayColor(const Clip &c, const QColor &manualColor)
{
    return c.type == Clip::Manual ? manualColor : c.typeColor();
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

    // 用新一批「同来源」生成断点替换旧的一批：先删掉该视频里所有 type 类型的断点，再写入 clips。
    // 断点检测与 AI 自动断点是"重新生成"语义——重跑一次应替换上一次的结果，而不是越堆越多；
    // 手动断点与其他来源的断点不受影响。clips 为空即"这次没检测到"，该类型的旧断点一并清掉。
    void replaceGenerated(const QString &videoPath, const QVector<Clip> &clips, Clip::Type type);

    // 覆盖写入（关键字/场景整段检测后用）
    void setClips(const QString &videoPath, const QVector<Clip> &clips);

    bool removeClipAt(const QString &videoPath, int index);
    void clearClips(const QString &videoPath);

    // 从本地 SQL 载入该视频的断点（内存无缓存时调用一次）；持久化由各写方法自动完成
    void loadClips(const QString &videoPath);

signals:
    void clipsChanged(const QString &videoPath);

private:
    explicit ClipStore(QObject *parent = nullptr);
    static void normalize(QVector<Clip> &list);
    void persist(const QString &videoPath); // 把当前断点列表写回本地 SQL

    QMap<QString, QVector<Clip>> m_clips;
};

#endif // CLIPSTORE_H
