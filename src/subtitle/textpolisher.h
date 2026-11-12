// ===== AI 字幕校对器：把 ASR 粗识别文本交给大模型纠错，再写回字幕库。
//        通道：仅在线 API（OpenAI 兼容，默认智谱 glm-4-flash-250414；本地 Qwen 通道
//        已于 2026-11-10 移除——识别链保持本地全离线，文本后处理统一云端）。
//        策略：先显示粗识别文本保证"边看边出"，校对在后台异步完成，按行号一一对应
//        原位替换文本(不动时间轴)；行数对不上则整批保留原文，绝不改写语义。
//        在线失败：该块保留原文；本轮余下块快速跳过（冷却期满自动重试在线）。
#ifndef TEXTPOLISHER_H
#define TEXTPOLISHER_H

#include "generationguard.h"
#include "subtitletypes.h"

#include <QVector>
#include <atomic>
#include <memory>

class TextPolisher : public QObject
{
    Q_OBJECT
public:
    explicit TextPolisher(QObject *parent = nullptr);
    ~TextPolisher() override;

    // 已配置在线 API Key 即视为可用；未配置时 polishAsync 直接跳过（调用方给指引）
    bool available() const;
    bool onlineAvailable() const; // 已配置在线 API Key
    // 校对一批字幕（异步排队，完成后写回 SubtitleStore 并发 polished）
    void polishAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues);
    // 只取消某个视频的校对（排队块丢弃；在跑的块结果作废），其他视频不受影响
    void cancelFor(const QString &videoPath);
    // 清空队列；当前正在跑的窗口结果作废
    void stop();
    // 并行通道上限（默认 2 = 免费档红线；收费档由管线按模型档位放宽逼近上限）
    void setChannelCap(int cap) { m_channelCap = cap; }

signals:
    void polished(const QString &videoPath); // 校对结果已写回存储
    // 每块校对流程结束（无论成功/行对齐失败都会发；被 stop/cancelFor 作废的不发）。
    // changed = 本块实际采纳的修正行数（0 = 该块无需修正/保留原文）。
    // 供任务队列按块计数推进“优化字幕”任务并如实汇报修正量
    void chunkFinished(const QString &videoPath, int changed);
    // 在线请求失败（每轮只提示一次）：该块保留原文，本轮余下块快速跳过，
    // 冷却期满自动重试在线（不再有本地回退通道）
    void onlineDown(const QString &videoPath);

private:
    struct Job
    {
        QString path;
        QVector<Subtitle::Cue> cues;
    };
    // 在途块（双块并行）：cancel 指针每块唯一，既是精确作废句柄也是
    // 摘表匹配键（并行块共用同一批代次，不能按 gen 摘）
    struct InFlight
    {
        QString path;
        std::shared_ptr<std::atomic<bool>> cancel;
    };
    void processQueue();
    void dispatchJob(int gen, const Job &job, bool useOnline);
    void finishJob(int gen, const std::shared_ptr<std::atomic<bool>> &cancel,
                   const Job &job, const QVector<QString> &lines);
    // 在线 API 通道（worker 线程内调用；HTTP 经 GUI 线程发出）。
    // 返回 false = 网络/HTTP 失败或返回无法按行解析 → 该块保留原文。
    bool runOnlineChunk(int expected, const QString &prompt, int maxTokens,
                        QVector<QString> *lines);

    QVector<Job> m_queue;
    QVector<InFlight> m_inFlights; // 在途块（GUI 线程维护）
    GenerationGuard m_generation;
    // 本轮校对中在线接口已失败 → 余下块快速跳过（保留原文），避免每块都等一次超时。
    // 重置不看瞬时队列状态（串行逐块喂时每块都"队列空闲"，会每块重撞在线），
    // 而是距上次失败满 kOnlineRetryCooldownMs 后的新一轮才重新尝试在线
    std::atomic<bool> m_onlineDown{false};
    std::atomic<qint64> m_lastOnlineFailMs{0};
    int m_channelCap = 2; // 并行在途块上限（免费档红线；收费档由调用方放宽）
};

#endif // TEXTPOLISHER_H
