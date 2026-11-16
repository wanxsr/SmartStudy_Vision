// ===== 思维导图生成：把某视频的「总结 + 知识点 + 知识卡片 + 断点」材料交给云端大模型，
//        整理成层级思维导图（中心主题 → 分支 → 要点叶子）。
//        关键设计（与 KnowledgeExtractor 同一套防幻觉思路）：材料按行编号交给模型，
//        叶子节点只回 "ref":行号——时间/来源/原文由本类按行号反查，模型不需要推算时间。
//        输出为严格 JSON（{"title":...,"children":[...]}），解析容错见 MindMap::parseLlmJson。
#ifndef MINDMAPGENERATOR_H
#define MINDMAPGENERATOR_H

#include "knowledgestore.h" // KnowledgePoint
#include "mindmap.h"

#include <QPair>
#include <QString>
#include <QVector>
#include <atomic>
#include <memory>

#include "cardstore.h" // KnowledgeCard（buildMaterialLines 形参）

class QNetworkReply;

class MindMapGenerator : public QObject
{
    Q_OBJECT
public:
    explicit MindMapGenerator(QObject *parent = nullptr);
    ~MindMapGenerator() override;

    bool available() const; // 已配在线 API Key 即就绪

    // 一条材料行：模型看到的编号行 + 反查用的出处
    struct MaterialLine
    {
        qint64 ms = 0;  // 出处时间（0 = 无）
        QString text;   // 展示给模型的文本（也是叶子的 note 原文）
        int source = MindMap::None;
    };

    // 把四路材料整理成编号行（总结行清洗时间戳/序号/markdown；知识点/卡片/断点带前缀；
    // 去重、限 maxLines 行）。由 TaskManager::beginMindMap 调用。
    // maxLines=180：材料行数直接驱动模型输出规模（每行都可能被 ref）——行太多导图
    // JSON 超出 max_tokens 被截断（实测 2048 上限下大材料必现「模型输出无效」）。
    static QVector<MaterialLine> buildMaterialLines(
        const QString &summary, const QVector<KnowledgePoint> &points,
        const QVector<KnowledgeCard> &cards,
        const QVector<QPair<qint64, QString>> &clips, int maxLines = 180);

    // 生成（异步，一次云端请求）。finish 返回的根节点带反查好的时间戳与出处。
    // 结果经质量体检不达标时自动换措辞重试一次（2026-10-18）。
    void generateAsync(const QString &videoPath, const QVector<MaterialLine> &lines);
    void stop(); // 中止在跑请求并作废在途结果

signals:
    void finished(const QString &videoPath, const MindMap::Node &root);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info);

private:
    // 发一次请求（attempt 从 0 起；rejectReason 非空=上一轮被体检退回的原因，
    // 追加进提示词纠偏）。gen 为本代次号（stop 后失效）。
    void startRequest(int gen, const QString &videoPath, const QVector<MaterialLine> &lines,
                      int attempt, const QString &rejectReason);

    bool m_busy = false;
    std::atomic<int> m_generation{0};
    QNetworkReply *m_reply = nullptr; // 在跑请求（供 stop 中止；对象由 LlmUtils 释放）
    // 云端并发闸排队请求的取消句柄（startRequest 换新；stop 置位撤回还没出队的请求）
    std::shared_ptr<std::atomic<bool>> m_queueCancel;
    // 第一轮已解析成功、被质量体检退回重试时的成果暂存：重试轮若彻底失败
    //（解析无效）则回落采用它，不让"更好的尝试"毁掉已有的可用结果
    MindMap::Node m_retryFallback;
    bool m_hasRetryFallback = false;
};

#endif // MINDMAPGENERATOR_H
