// ===== 知识点抽取：把某视频的「内容总结 + 知识卡片 + 断点」交给云端大模型，
//        提取可跨视频检索的知识点（概念/术语/方法/定理/题型）。
//        关键设计：材料按行编号后交给模型，模型只回「行号. 知识点 | 别名」——
//        行号再映射回该行出处时间，模型不需要（也不应该）自己推算时间，
//        避免时间格式五花八门导致解析失败；出处片段由时间反查字幕原文得到。
#ifndef KNOWLEDGEEXTRACTOR_H
#define KNOWLEDGEEXTRACTOR_H

#include "cardstore.h"
#include "knowledgestore.h"
#include "subtitletypes.h"

#include <QObject>
#include <QPair>
#include <QString>
#include <QVector>
#include <atomic>
#include <memory>

class QNetworkReply;

class KnowledgeExtractor : public QObject
{
    Q_OBJECT
public:
    explicit KnowledgeExtractor(QObject *parent = nullptr);
    ~KnowledgeExtractor() override;

    bool available() const; // 已配在线 API Key 即就绪

    // 从总结、知识卡片与断点里抽取知识点（异步，一次云端请求）。
    // clips 为 {时间ms, 标签}；cues 仅用于按时间反查出字幕原文当出处片段。
    void extractAsync(const QString &videoPath, const QString &summary,
                      const QVector<QPair<qint64, QString>> &clips,
                      const QVector<KnowledgeCard> &cards,
                      const QVector<Subtitle::Cue> &cues);
    void stop(); // 中止在跑请求并作废在途结果

signals:
    void finished(const QString &videoPath, const QVector<KnowledgePoint> &points);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info);

private:
    bool m_busy = false;
    std::atomic<int> m_generation{0};
    QNetworkReply *m_reply = nullptr; // 在跑请求（供 stop 中止；对象由 LlmUtils 释放）
    // 云端并发闸排队请求的取消句柄（extractAsync 换新；stop 置位撤回还没出队的请求）
    std::shared_ptr<std::atomic<bool>> m_queueCancel;
};

#endif // KNOWLEDGEEXTRACTOR_H
