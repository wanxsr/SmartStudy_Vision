// ===== 观看历史存储：AppData 下 SQLite 记录每个视频的最后播放位置/次数/时长。
//        用于课程列表"播过"标记、打开续播；文件丢失时可手动清除对应记录。
#ifndef HISTORYSTORE_H
#define HISTORYSTORE_H

#include <QList>
#include <QObject>
#include <QString>

// 一条观看历史（毫秒级，updatedAt 为毫秒时间戳）
struct HistoryRecord
{
    QString path;
    QString name;
    qint64 lastPositionMs = 0;
    qint64 durationMs = 0;
    int playCount = 0;
    qint64 updatedAt = 0;
};

// 一条字幕成稿记录（识别/校对/编辑完成后的文本，与观看历史同库同文件，
// 续播记录和字幕文本一起随视频走）。cuesJson 为 Cue 数组 JSON。
struct SubtitleTextRecord
{
    QString path;
    qint64 videoSize = 0;    // 落库时的视频文件大小（新鲜度校验）
    qint64 videoMtimeMs = 0; // 落库时的视频修改时间（新鲜度校验）
    QString model;           // 生成引擎标识（sensevoice/mock）
    QString cuesJson;        // Cue 数组 JSON（s/e/t/k）
    bool complete = false;   // 已保存/可直接调用（识别完毕即可；不要求已做 AI 校对）
    bool recognized = false; // 识别完毕（整片覆盖完成）
    bool polished = false;   // AI 校对已在该稿上完整跑过一轮（手动触发，即使一字未改）
};

// 观看历史存储单例（QSqlDatabase 非线程安全，全程在 GUI 线程使用）
class HistoryStore : public QObject
{
    Q_OBJECT
public:
    static HistoryStore &instance();

    bool isAvailable() const { return m_dbOk; }
    bool hasRecord(const QString &path) const;
    HistoryRecord recordFor(const QString &path) const;
    QList<HistoryRecord> all() const;

    // 打开视频时调用一次：计数 +1；无记录则新建
    void noteOpened(const QString &path);
    // 播放位置节流更新：写最后播放位置/时长/时间戳（upsert）
    void recordPosition(const QString &path, qint64 positionMs, qint64 durationMs);
    void removeRecord(const QString &path);

    // 字幕成稿记录（upsert；removeRecord 不连带删除——字幕与历史独立生命周期，
    // 移除课程时由 purgeVideoData 显式调 removeSubtitleText）
    bool subtitleTextFor(const QString &path, SubtitleTextRecord *out) const;
    bool setSubtitleText(const QString &path, qint64 videoSize, qint64 videoMtimeMs,
                         const QString &model, const QString &cuesJson, bool complete,
                         bool recognized, bool polished);
    void removeSubtitleText(const QString &path);

    // 断点标签记录（ClipStore 序列化的 JSON 字符串；upsert，移除课程时显式调 removeClips）
    QString clipsJsonFor(const QString &path) const;
    void setClips(const QString &path, const QString &clipsJson);
    void removeClips(const QString &path);

    // ---- 文献阅读状态卡 + 跨会话记忆（P0a-3，2026-11-15："记得我、能累积"）----
    // path 一篇文献；status 0=未读 1=在读 2=已读；progressPage 上次读到页；
    // memoryJson = 最近深读问题摘要数组（跨会话注入深读提示词）
    struct PaperReading
    {
        int status = 0;
        int progressPage = 0;
        QString memoryJson; // ["问句摘要", …] 最近 5 条
    };
    PaperReading readingFor(const QString &path) const;
    void setReadingProgress(const QString &path, int status, int progressPage); // 打开/翻页即写
    void appendPaperMemory(const QString &path, const QString &questionBrief); // 深读完成追加
    void removeReading(const QString &path);

    // ---- 文献批注 v2（2026-11-16 交互改版：点击页面行框取内容/位置，不再手贴引文）----
    struct PaperAnnotation
    {
        int id = 0;
        int page = 0;
        QString quote; // 批注锚定的原文（点击处行框文本；扫描页无文字层时为空）
        QString note;
        QString posJson; // 点击处行框几何（bboxJson 原样，页点坐标多边形；高亮渲染 v1.1 用）
    };
    QVector<PaperAnnotation> annotationsFor(const QString &path) const; // created_at 升序
    int addPaperAnnotation(const QString &path, int page, const QString &quote,
                           const QString &note,
                           const QString &posJson = QString()); // 返回 id（失败 -1）
    void removePaperAnnotation(int id);

    // ---- 图表页理解缓存（P1：视觉模型产出的图表描述，深读附加材料；诚实标注"可能失真"）----
    // pagesJson = [{"page":N,"desc":"…"}, …]（一篇一条记录，整批替换）
    QString paperFiguresFor(const QString &path) const;
    void setPaperFigures(const QString &path, const QString &pagesJson);

    // ---- 整篇翻译术语表（P1：跨页术语一致性的持久化底座）----
    // glossJson = {"英文术语":"定译中文", …}（首页材料一次生成，整篇翻译逐页注入）
    QString paperGlossaryFor(const QString &path) const;
    void setPaperGlossary(const QString &path, const QString &glossJson);

    // 内容总结成稿记录（云端生成后落库，随视频走；videoSize/videoMtime 做新鲜度校验）
    bool summaryTextFor(const QString &path, QString *out, qint64 *outVideoSize,
                        qint64 *outVideoMtime) const;
    void setSummaryText(const QString &path, const QString &summaryText, qint64 videoSize,
                        qint64 videoMtime);
    void removeSummary(const QString &path);

    // 退出前调用：显式关闭并归还 QSqlDatabase 连接，避免 Qt 退出清理阶段挂起
    void shutdown();

private:
    explicit HistoryStore(QObject *parent = nullptr);
    bool ensureDb();
    bool m_dbOk = false;
    QString m_dbPath;
};

#endif // HISTORYSTORE_H