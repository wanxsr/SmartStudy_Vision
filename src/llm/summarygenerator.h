// ===== 智能总结生成器：把视频字幕转录交给在线 LLM 生成结构详细的中文学习笔记。
//        后端：OpenAI 兼容 API（默认指向免费大模型 GLM-4-Flash-250414，用户可在设置里换任意兼容服务）。
//        短转录一次调用直接出详细笔记；长转录走"分块详细笔记 → 全片导读一次调用 →
//        本地拼接成稿"（不把全部细节再喂给终稿，规避云端单次输出上限截断），
//        全程异步；失败直接报错；stop() 可终止/作废。
#ifndef SUMMARYGENERATOR_H
#define SUMMARYGENERATOR_H

#include "generationguard.h"
#include "subtitletypes.h"

#include <QHash>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

class QNetworkReply;

// 视觉模型（默认 glm-4v-flash）的硬限制，实测得来，超了直接 HTTP 400：
// 单次最多 5 张图、max_tokens ≤ 1024。抓帧侧（TaskManager）与请求侧都须按它来，故集中在此。
constexpr int kVisionMaxFrames = 5;
constexpr int kVisionMaxTokens = 1024;

class SummaryGenerator : public QObject
{
    Q_OBJECT
public:
    explicit SummaryGenerator(QObject *parent = nullptr);
    ~SummaryGenerator() override;

    // 已配在线 API Key 即就绪
    bool available() const;
    // 生成该视频字幕的结构化总结（异步，结果经 finished 信号返回）。
    // frames 非空 → 图文总结模式：断点画面帧 + 字幕一起交给在线视觉模型（如 glm-4v-flash）。
    void generateAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                       const QVector<QPair<qint64, QString>> &frames = {});
    // 终止在跑的请求并作废在途结果
    void stop();

signals:
    void finished(const QString &videoPath, const QString &markdown); // 总结文本（纯文本）
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info); // 进度描述（分块/合并中…）
    // 流式增量：已累积到当前的全文（不是增量片段），按 kPartialIntervalMs 节流。
    // 只在用户看得见的那几次调用（单次调用/终稿/图文）发；map/合并分块不发（中间产物，无人看）。
    void partial(const QString &videoPath, const QString &markdown);

private:
    // 一批提示词并发执行，结果按下标归位保持顺序，全部完成后回调 done(bullets)
    void runBatch(int gen, const QString &path, const QStringList &prompts,
                  const std::function<void(const QStringList &)> &done);
    void launchBatch(int gen, const QString &path);
    // 发送指定下标的块（countPending=false 用于 429 重发：占位从未释放，不重复计数）
    void sendBatchChunk(int gen, const QString &path, int idx, bool countPending);
    // 限流（429）退避：每块至多重试一次（15 秒后重发）。返回 true=已安排重试。
    // 与提炼多路（QaAgent::tryRetryJob）同款——共享免费 Key 的消费者都要能扛突增限流。
    bool tryRetryMapChunk(int gen, const QString &path, int idx, const QString &reason);
    // 长视频收尾：各块详细笔记 → 一次云端调用产全片导读 → 本地拼接成稿
    // （导读失败不整体失败：Logger 记录后仍交付详细笔记正文）
    void runOutline(int gen, const QString &path, const QStringList &chunkNotes);
    void finish(int gen, const QString &path, const QStringList &items);
    void finishFail(int gen, const QString &path, const QString &reason);

    // 一次在线调用；成功回调 out，失败回调 reason。showProgress 为真时边收边发 partial。
    void runPrompt(int gen, const QString &path, const QString &prompt, int maxNewTokens,
                   bool showProgress,
                   const std::function<void(const QString &out)> &ok,
                   const std::function<void(const QString &reason)> &fail);
    void runOnlinePrompt(int gen, const QString &path, const QString &prompt, int maxNewTokens,
                         bool showProgress,
                         const std::function<void(const QString &out)> &ok,
                         const std::function<void(const QString &reason)> &fail);

    bool m_busy = false;
    GenerationGuard m_generation;
    QSet<QNetworkReply *> m_replies;         // 在途在线请求（供 stop 全部中止）
    // 云端并发闸排队请求的取消句柄（generateAsync 换新；stop 置位撤回还没出队的请求）
    std::shared_ptr<std::atomic<bool>> m_queueCancel;

    QStringList m_mapQueue;                    // 一批待跑提示词
    QVector<QString> m_mapResults;             // 按块下标归位的结果（空=失败跳过）
    int m_mapIndex = 0;                        // 下一个待发块下标
    int m_mapPending = 0;                      // 在途请求数（429 退避等待中也占位，防提前收尾）
    QHash<int, int> m_mapRetried;             // 每块已 429 重试次数（阶梯退避，上限 2 次）
    std::function<void(const QStringList &)> m_mapDone; // 本批全部完成后的回调
    QVector<QPair<qint64, QString>> m_pendingFrames; // 本次生成的断点画面（视觉模式，{时间ms, jpg路径}）
};

#endif // SUMMARYGENERATOR_H
