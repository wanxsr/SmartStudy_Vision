// ===== 知识文档库：双层架构下唯一用户可见的知识产物（Agent 是唯一写手）。
//        模型：documents 表（title/type/source_path 三元组唯一；再生成 version+1）。
//        type 为开放字符串，现行取值：
//          summary        内容总结（源=视频，正文即总结 Markdown）
//          card           知识卡片聚合（源=视频，逐卡小节）
//          qa_note        问答笔记（源=视频，答疑/提炼成稿）
//          point_index    知识点索引（源=视频，聚合行）
//          mindmap        知识地图（源=视频，缩进大纲）
//          keyframes      关键画面（源=视频，thumbs/ 相对图片引用）
//          quiz           自测题（源=视频，callout 折叠答案）
//          literature     文献检索点评（源=PDF 或空）
//          comparison     文献对比（源=空，来源见 sources_json）
//        组装与迁移共用 DocExport 导出的组稿纯函数（docexporter.h）——单一实现。
#ifndef DOCUMENTSTORE_H
#define DOCUMENTSTORE_H

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QVector>

struct KnowledgeDocument
{
    int id = 0;
    QString title;
    QString type;
    QString sourcePath;   // 主来源绝对路径（视频/PDF；空 = 无挂靠的独立文档）
    QString bodyMd;
    QString sourcesJson;  // 来源与元数据 JSON（video_size/src_hash/文献列表…）
    int version = 1;      // 同键再生成次数（1=首版）
    QDateTime updated;
};

class DocumentStore : public QObject
{
    Q_OBJECT
public:
    static DocumentStore &instance();

    // upsert：同 (title, type, source_path) → 覆盖正文且 version+1；新键 version=1。
    // 返回文档 id（失败 -1）。skipIfExist=true 时已存在则原样跳过（迁移幂等用）。
    int upsertDocument(const QString &title, const QString &type,
                       const QString &sourcePath, const QString &bodyMd,
                       const QString &sourcesJson, bool skipIfExist = false);
    QVector<KnowledgeDocument> allDocuments() const;              // updated_at 降序
    QVector<KnowledgeDocument> documentsByType(const QString &type) const;
    KnowledgeDocument documentById(int id) const;                 // 找不到返回 id=0
    int documentCount() const;
    bool removeDocument(int id);
    bool updateBody(int id, const QString &bodyMd);               // 手动编辑/再生成覆盖（version+1）

    // 视频派生文档刷新：按该视频源内当前状态组装 summary/card/point_index/mindmap/
    // keyframes/quiz 六类并 upsert（空类跳过不删）。迁移器与任务完成回调共用同一实现。
    // 返回本次实际写入的文档数。
    int refreshDerivedDocumentsFor(const QString &videoPath);

    // 一次性迁移：枚举旧容器（summary/knowledge_card/knowledge_point/mindmap/
    // doc_assets）里出现过的全部视频路径 → 逐个 refreshDerivedDocumentsFor；
    // 旧答疑卡（knowledge_card type=Qa）聚合为 qa_note 文档。
    // QSettings doc/migratedV1 门控幂等；旧表保留不删（内部中间产物语义）。
    void migrateLegacyIfNeeded();

signals:
    void changed(); // 写入/删除后发出（知识库与助手右侧实例同步刷新）

private:
    explicit DocumentStore(QObject *parent = nullptr);
    bool ensureDb() const;

    mutable bool m_dbOk = false;
};

#endif // DOCUMENTSTORE_H
