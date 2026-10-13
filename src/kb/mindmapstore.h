// ===== 思维导图库：AI 生成的每视频层级导图缓存（history.db，模式仿 KnowledgeStore）。
//        与观看历史同库，但表与 SQL 由本类自持，HistoryStore 只管连接；
//        独立成模块便于整体摘除。写入按视频整行替换（重复生成不累积脏数据）；
//        src_hash 记录生成时的材料指纹（总结+知识点数+卡片数），材料变了界面可提示重生成。
//        QSqlDatabase 非线程安全，本类全程在 GUI 线程使用。
#ifndef MINDMAPSTORE_H
#define MINDMAPSTORE_H

#include <QObject>
#include <QString>

#include "mindmap.h"

class MindMapStore : public QObject
{
    Q_OBJECT
public:
    static MindMapStore &instance();

    // 整行替换某视频的导图（root 须有非空 title）；返回是否写入成功
    bool set(const QString &path, const MindMap::Node &root, const QString &srcHash);
    // 读取：root 有非空 title 即视为命中；srcHash 可为空指针
    bool get(const QString &path, MindMap::Node *root, QString *srcHash = nullptr) const;
    // 移除课程：清该视频的导图（有删除才发 changed）
    void removeFor(const QString &path);

signals:
    void changed(const QString &videoPath); // 写入/删除后发出（知识页自动刷新）

private:
    explicit MindMapStore(QObject *parent = nullptr);
    bool ensureDb() const; // 懒建表；只在 GUI 线程调用

    mutable bool m_dbOk = false;
};

#endif // MINDMAPSTORE_H
