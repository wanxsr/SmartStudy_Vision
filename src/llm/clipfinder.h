// ===== 云端断点识别与命名（默认 GLM-4-Flash-250414）：
//  ① findAsync  —— 把整片字幕交给大模型，自动找出每个「题目/知识点/章节」的起始位置（带标签）。
//                   字幕长时自动分段串行请求，进度经 stateChanged 上报；数量按全片时长收敛。
//  ② labelAsync —— 本地检测（关键词/段落）只给位置不给含义，这里把每个位置前后几句字幕
//                   交给大模型起一个短标签，让断点表一眼能看懂。
#ifndef CLIPFINDER_H
#define CLIPFINDER_H

#include "generationguard.h"
#include "subtitletypes.h"

#include <QObject>
#include <QPair>
#include <QString>
#include <QVector>
#include <atomic>
#include <memory>

class QNetworkReply;

class AiClipFinder : public QObject
{
    Q_OBJECT
public:
    explicit AiClipFinder(QObject *parent = nullptr);
    ~AiClipFinder() override;

    // 已配在线 API Key 即就绪（云端）
    bool available() const;

    // 从字幕中自动提取关键断点；结果经 finished 返回 (startMs, label) 列表。
    // guidance 为用户关注点（空=自动按题目/知识点切分）；durationMs 用于推算合理的目标数量。
    void findAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                   const QString &guidance, qint64 durationMs);

    // 给已有断点位置起短标签（本地检测出的位置交给云端命名）。
    // 结果经 finished 返回 (startMs, label)；AI 没给到的位置不会出现在结果里，由调用方兜底。
    void labelAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                    const QVector<qint64> &positions);

    void stop(); // 中止在跑请求并作废在途结果

signals:
    void finished(const QString &videoPath, const QVector<QPair<qint64, QString>> &boundaries);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info);

private:
    // 逐段请求自动断点（index 越界即收尾）
    void requestChunk(int index);
    void finishChunks();
    // 把模型返回的"行号. 标签"映射回字幕起始时间（行号为整片全局编号）
    void parseBoundaries(const QVector<Subtitle::Cue> &cues, const QString &text,
                         QVector<QPair<qint64, QString>> *out) const;

    bool m_busy = false;
    GenerationGuard m_generation;
    QNetworkReply *m_reply = nullptr; // 在跑请求（供 stop 中止；对象由 LlmUtils 释放）
    // 云端并发闸排队请求的取消句柄（每次 findAsync/labelAsync 换新；stop 置位撤回还没出队的请求）
    std::shared_ptr<std::atomic<bool>> m_queueCancel;

    // ---- findAsync 的运行状态（分段串行）----
    QString m_path;
    QString m_guidance;                         // 用户关注点（空=自动切分）
    QVector<Subtitle::Cue> m_cues;              // 整片字幕（行号按它的下标换算）
    QVector<QPair<int, int>> m_chunks;          // 每段 = [起始下标, 条数)
    QVector<QPair<qint64, QString>> m_found;    // 已收集的断点
    int m_target = 0;                           // 目标断点数（由时长推算）
    int m_chunkIndex = 0;
};

#endif // CLIPFINDER_H
