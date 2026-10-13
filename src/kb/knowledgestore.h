// ===== 知识点库：把视频里可检索的知识点落库，供跨视频检索（如「多模态」）。
//        与观看历史同库（history.db），但表与 SQL 由本类自持，HistoryStore 只管连接——
//        知识点是"知识映射"方向的新能力，独立成模块便于整体摘除。
//        写入按视频整批替换（重复抽取不累积脏数据）；检索为词面匹配（term/别名/出处片段）。
//        QSqlDatabase 非线程安全，本类全程在 GUI 线程使用。
#ifndef KNOWLEDGESTORE_H
#define KNOWLEDGESTORE_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

// 一个知识点：从某视频的总结/断点里抽取出来的、可跨视频检索的条目。
struct KnowledgePoint
{
    int id = 0;          // 库内自增 id（单条手动编辑/删除用；0 = 未落库）
    QString path;        // 来源视频绝对路径
    QString term;        // 知识点名（如"多模态"）
    QStringList aliases; // 别名/同义词（同样参与检索）
    qint64 startMs = 0;  // 出处时间（毫秒；0 = 未知）
    QString snippet;     // 出处字幕片段（检索命中后回喂给大模型当上下文）
    QString source;      // 抽取来源：'clip' | 'summary' | 'cards' | 'manual'
};

// 一次检索命中
struct KnowledgeHit
{
    KnowledgePoint point;
    int score = 0;       // 命中强度：term 命中 3、别名 2、仅片段出现 1，多词累加
    QStringList matched; // 命中的检索词
};

class KnowledgeStore : public QObject
{
    Q_OBJECT
public:
    static KnowledgeStore &instance();

    // 整批替换某视频的知识点（按 term 去重）；返回写入条数，-1 = 库不可用
    int replaceFor(const QString &path, const QVector<KnowledgePoint> &points);
    // 只替换指定来源（source）的知识点，其他来源保留——供"知识卡片"管线刷新自己
    // 产出的概念/公式/例题条目，不碰「抽取知识点」等旧来源的数据
    int replaceSourceFor(const QString &path, const QString &source,
                         const QVector<KnowledgePoint> &points);
    void removeFor(const QString &path); // 移除课程：清该视频的全部知识点
    int countFor(const QString &path) const;
    // 某视频的知识点（按出处时间排序；知识点管理面板用，数据量=条目级）
    QVector<KnowledgePoint> pointsFor(const QString &path) const;
    // 全量读取（知识地图聚合用；数据量=知识点条数，GUI 线程一次查询可承受）
    QVector<KnowledgePoint> all() const;

    // ---- 单条手动管理（知识中心「知识点」面板的新增/编辑/删除）----
    // 新增一条：成功回填 p->id 并返回该 id；同视频已有同名 term 视为重复返回 -1
    int addPoint(KnowledgePoint *p);
    // 按 id 更新 term/别名/出处时间/片段（source 与 path 不变）；term 撞同视频其他条目返回 false
    bool updatePoint(const KnowledgePoint &p);
    bool removePoint(int id);

    // 跨视频检索：任一词命中 term/别名/片段即入选，按 score 降序（同分按出处时间靠前）
    QVector<KnowledgeHit> search(const QStringList &terms, int limit = 40) const;

signals:
    void changed(); // 知识点增删后发出（界面/索引刷新）

private:
    explicit KnowledgeStore(QObject *parent = nullptr);
    // 确保连接可用且表已建（懒建；只在 GUI 线程调用）
    bool ensureDb() const;

    mutable bool m_dbOk = false;
};

#endif // KNOWLEDGESTORE_H
