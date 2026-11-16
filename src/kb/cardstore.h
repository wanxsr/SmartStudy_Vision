// ===== 知识卡片库：内容 Agent 的产物存储（分段卡/答疑卡/断点卡）。
//        与观看历史同库（history.db），表与 SQL 由本类自持（模式仿 KnowledgeStore）——
//        卡片是"知识映射"方向的核心数据，独立成模块便于整体摘除。
//        写入语义：分段卡按视频整批替换（重复生成不累积脏数据）；答疑/断点卡单条追加。
//        export_manifest 记录"卡片 → Obsidian 导出文件"的映射与内容指纹，供增量同步；
//        frame_ocr 缓存断点帧的云端识别文字（同一帧不重复识别，二期 OCR 使用）。
//        QSqlDatabase 非线程安全，本类全程在 GUI 线程使用。
#ifndef CARDSTORE_H
#define CARDSTORE_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

// 一张知识卡片：由分段总结/答疑/手动断点产生，可导出为 Obsidian 笔记。
struct KnowledgeCard
{
    enum Type { Segment = 0, Qa = 1, Breakpoint = 2, Overview = 3 };

    int id = 0;          // 库内自增 id（Obsidian frontmatter 的 card_id / 增量同步键）
    QString path;        // 来源视频绝对路径
    int type = Segment;  // 卡片大类
    QString subType;     // 细类：summary|keypoint|concept|formula|example（Segment 卡由 LLM 判定）
    QString title;       // 简短标题
    QString summary;     // 摘要正文（100~150 字核心概括；Qa 卡=答案，可含 [HH:MM:SS] 时间引用）
    QString detail;      // 详细讲解（分段卡：按类型给定义/原理/推导/解题步骤等；空=无）
    QStringList keywords;
    qint64 startMs = 0;  // 卡片对应的时间区间（Qa 卡=问题提出时的播放位置）
    qint64 endMs = 0;    // <= startMs 表示无范围
    QString thumbPath;   // 断点帧缩略图路径（二期；空=无配图）
    QString ocrText;     // 卡片关联的画面 OCR 文字（二期；空=未识别）
    qint64 createdAt = 0;
    qint64 updatedAt = 0;

    QString typeName() const;                            // 分段/答疑/断点/总览
    static QString subTypeName(const QString &subType);  // 总结/重点/概念/公式/例题/…
};

// 导出清单一行：卡片 → Vault 内相对路径 + 内容指纹（增量同步：内容没变不重写）
struct CardManifestEntry
{
    int cardId = 0;
    QString relPath;     // 相对 Vault 根（正斜杠），如 知映/课程名/00-12_标题.md
    QString contentHash; // 导出内容的 SHA1
};

class CardStore : public QObject
{
    Q_OBJECT
public:
    static CardStore &instance();

    // 分段卡整批替换某视频的同类型卡（重复生成不堆积）；返回写入条数，-1 = 库不可用
    int replaceSegmentCards(const QString &path, QVector<KnowledgeCard> cards);
    // 追加单张卡（答疑/断点卡）；成功回填 card->id 并返回该 id，失败返回 -1
    int addCard(KnowledgeCard *card);
    // 手动编辑：按 id 更新可编辑字段（类型/细类/标题/摘要/详解/关键词/时间区间），
    // created_at 保留、updated_at 刷新；id<=0 或库不可用返回 false
    bool updateCard(const KnowledgeCard &card);
    bool removeCard(int cardId);
    QVector<KnowledgeCard> cardsFor(const QString &path) const; // 按 start_ms 排序
    KnowledgeCard cardById(int cardId) const;                   // 找不到返回 path 为空的对象
    int countFor(const QString &path) const;
    void removeFor(const QString &path); // 移除课程：清该视频全部卡片+导出清单+OCR 缓存

    // ---- 导出清单（Obsidian 增量同步）----
    QVector<CardManifestEntry> manifestFor(const QString &path) const;
    bool setManifest(int cardId, const QString &relPath, const QString &contentHash);
    void removeManifest(int cardId);
    void removeManifestFor(const QString &path);
    // 全库清理指向已不存在卡片的清单行（分段卡整批替换会留下旧 id 的行）；返回删除行数
    int removeOrphanManifests();

    // ---- 断点帧 OCR 缓存（键 = 视频路径+时间+视频内容指纹，视频被改动自动失效）----
    bool ocrFor(const QString &path, qint64 timeMs, qint64 videoSize, qint64 videoMtimeMs,
                QString *out) const;
    void setOcr(const QString &path, qint64 timeMs, qint64 videoSize, qint64 videoMtimeMs,
                const QString &text);
    // 枚举该视频全部有效帧 OCR（对齐「视频时刻↔讲义页」用）：指纹不符的行跳过不返回
    QVector<QPair<qint64, QString>> ocrListFor(const QString &path, qint64 videoSize,
                                               qint64 videoMtimeMs) const;
    void removeOcrFor(const QString &path);

signals:
    void changed(const QString &videoPath); // 卡片增删改后发出（面板刷新）

private:
    explicit CardStore(QObject *parent = nullptr);
    bool ensureDb() const; // 懒建表；只在 GUI 线程调用

    mutable bool m_dbOk = false;
};

#endif // CARDSTORE_H
