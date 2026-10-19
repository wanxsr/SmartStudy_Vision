// ===== 知识卡片生成器：把分段融合后的内容分段批量交给在线 LLM，
//        每段产出一张结构化知识卡片（标题/摘要/关键词/类型，设计文档模块 4）。
//        请求侧复用 LlmUtils::postChat（OpenAI 兼容，默认免费 GLM-4-Flash-250414）；
//        多段合包（一包一个请求，控网络往返），并发在途请求、结果按包下标归位
//        （复用 SummaryGenerator 的 runBatch 滑动窗口模式）；代次守卫 + stop() 作废。
//        模型输出约定为严格 JSON 数组；解析带围栏剥离与编号纠偏，坏行丢弃不整体失败。
#ifndef CARDGENERATOR_H
#define CARDGENERATOR_H

#include "cardstore.h"
#include "segmenter.h"

#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>
#include <atomic>
#include <functional>

class QNetworkReply;

// 断点帧便签：卡片配图（缩略图）+ 画面 OCR 文字（二期：结合断点画面生成）
struct CardFrameNote
{
    qint64 timeMs = 0;
    QString jpgPath;  // 缩略图路径（空=无配图）
    QString ocrText;  // 画面文字识别结果（空=未识别）
};

// 解析相关的纯函数（命名空间暴露便于离线单测 tools/cards_selftest.sh）：
namespace CardParse {
// 剥掉模型爱加的 markdown 代码围栏
QString stripJsonFences(const QString &in);
// 解析一包模型输出 → 卡片列表；idx 映射回全局段起止时间；坏条目丢弃不整体失败
QVector<KnowledgeCard> parseCardsResponse(const QString &rawOut,
                                          const QVector<SegmentFusion::ContentSegment> &segments);
} // namespace CardParse

class CardGenerator : public QObject
{
    Q_OBJECT
public:
    explicit CardGenerator(QObject *parent = nullptr);
    ~CardGenerator() override;

    bool available() const; // 已配在线 API Key 即就绪
    // 异步生成该视频全部分段的知识卡片；结果按段时间序经 finished 返回。
    // notes 非空（二期结合断点画面）：段内 OCR 文字并入提示词，缩略图落到卡片 thumbPath。
    void generateAsync(const QString &videoPath,
                       const QVector<SegmentFusion::ContentSegment> &segments,
                       const QVector<CardFrameNote> &notes = {});
    void stop(); // 中止在跑请求并作废在途结果

signals:
    // note 非空 = 部分包失败仍交出其余结果（如「第 2/5 包解析失败，已跳过」），让
    // 调用方如实告知覆盖不全，而不是报成功让人以为整片都产了卡
    void finished(const QString &videoPath, const QVector<KnowledgeCard> &cards,
                  const QString &note);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info); // 进度（生成知识卡片… 第 i/N 包）

private:
    // 一批提示词并发执行（滑动窗口），全部结束后回调 done
    void runBatch(const QStringList &prompts, const std::function<void()> &done);
    void launchBatch();
    void finish(const QVector<KnowledgeCard> &cards, const QString &note);
    void finishFail(const QString &reason);

    QString m_path;
    QVector<SegmentFusion::ContentSegment> m_segments; // 全部段（解析 idx 回填用）
    QVector<CardFrameNote> m_notes;                    // 断点帧便签（缩略图/画面文字）
    bool m_busy = false;
    std::atomic<int> m_generation{0};
    QSet<QNetworkReply *> m_replies; // 在途请求（供 stop 全部中止）

    QStringList m_packQueue;                  // 每包的提示词
    QVector<QVector<KnowledgeCard>> m_results; // 按包下标归位的卡片
    QVector<QString> m_failReasons;            // 各包失败原因（全空时用于整体报错）
    int m_packIndex = 0;                       // 下一个待发包下标
    int m_packPending = 0;                     // 在途包数
    int m_packTotal = 0;
    std::function<void()> m_done;              // 全部包完成后的回调
};

#endif // CARDGENERATOR_H
