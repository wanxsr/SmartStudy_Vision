// ===== 知识文档资产库：关键画面（AI 挑选）与自测题 的持久化（history.db）。
//        模式仿 MindMapStore：表与 SQL 由本类自持，HistoryStore 只管连接；
//        全程 GUI 线程使用。写入按 (视频, 类型) 整行替换；缩略图本体在
//        FrameGrabber::thumbDirFor 目录（本表只记文件名引用）。
#ifndef DOCASSETSTORE_H
#define DOCASSETSTORE_H

#include <QObject>
#include <QString>
#include <QVector>

#include "docassettypes.h"

class DocAssetStore : public QObject
{
    Q_OBJECT
public:
    static DocAssetStore &instance();

    // 整行替换某视频的关键画面/自测题（写成功发 changed）
    bool setKeyframes(const QString &path, const QVector<KeyframeItem> &items);
    bool setQuiz(const QString &path, const QVector<QuizItem> &items);
    // 读取：无记录/解析失败返回 false
    bool getKeyframes(const QString &path, QVector<KeyframeItem> *out) const;
    bool getQuiz(const QString &path, QVector<QuizItem> *out) const;
    bool hasKeyframes(const QString &path) const;
    bool hasQuiz(const QString &path) const;
    // 移除课程：清该视频全部资产（有删除才发 changed）
    void removeFor(const QString &path);

signals:
    void changed(const QString &videoPath); // 写入/删除后发出（知识文档页自动刷新）

private:
    explicit DocAssetStore(QObject *parent = nullptr);
    bool ensureDb() const; // 懒建表；只在 GUI 线程调用
    bool writeKind(const QString &path, const QString &kind, const QString &json);
    bool readKind(const QString &path, const QString &kind, QString *json) const;

    mutable bool m_dbOk = false;
};

#endif // DOCASSETSTORE_H
