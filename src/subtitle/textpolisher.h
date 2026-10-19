// ===== AI 字幕校对器：把 ASR 粗识别文本交给大模型纠错，再写回字幕库。
//        通道优先级：已配置在线 API → 在线大模型；否则/在线失败 → 本地 Qwen(1.5B)。
//        策略：先显示粗识别文本保证"边看边出"，校对在后台异步完成，按行号一一对应
//        原位替换文本(不动时间轴)；行数对不上则整批保留原文，绝不改写语义。
#ifndef TEXTPOLISHER_H
#define TEXTPOLISHER_H

#include "generationguard.h"
#include "subtitletypes.h"

#include <QVector>
#include <atomic>
#include <memory>

class QProcess;

class TextPolisher : public QObject
{
    Q_OBJECT
public:
    explicit TextPolisher(QObject *parent = nullptr);
    ~TextPolisher() override;

    // 在线 API 已配置 Key 即视为可用（优先在线）；否则要求本地 Qwen 模型 + 推理通道
    // （常驻 llama-server 优先，回退 llama-cli）就绪。不就绪时 polishAsync 直接跳过。
    bool available() const;
    bool onlineAvailable() const; // 已配置在线 API Key（字幕校对优先走在线）
    // 校对一批字幕（异步排队，顺序执行；完成后写回 SubtitleStore 并发 polished）
    void polishAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues);
    // 只取消某个视频的校对（排队块丢弃；在跑的块结果作废），其他视频不受影响
    void cancelFor(const QString &videoPath);
    // 清空队列；当前正在跑的窗口结果作废
    void stop();

signals:
    void polished(const QString &videoPath); // 校对结果已写回存储
    // 每块校对流程结束（无论成功/行对齐失败都会发；被 stop/cancelFor 作废的不发）。
    // changed = 本块实际采纳的修正行数（0 = 该块无需修正/保留原文）。
    // 供任务队列按块计数推进“优化字幕”任务并如实汇报修正量
    void chunkFinished(const QString &videoPath, int changed);
    // 本轮已配置在线 API，但请求失败/解析失败 → 已自动回退本地 Qwen（每轮只提示一次）
    void onlineFallback(const QString &videoPath);

private:
    struct Job
    {
        QString path;
        QVector<Subtitle::Cue> cues;
    };
    // 在途块（server 通道双块并行）：cancel 供 cancelFor(path) 精确作废单个视频的
    // 在途块而不误伤其它视频（stop() 仍走全局代次作废）
    struct InFlight
    {
        int gen;
        QString path;
        std::shared_ptr<std::atomic<bool>> cancel;
    };
    void processQueue();
    void dispatchJob(const Job &job, bool useOnline, bool localReady);
    void finishJob(int gen, const std::shared_ptr<std::atomic<bool>> &cancel,
                   const Job &job, const QVector<QString> &lines);
    // 本地 llama-server 通道（worker 线程内调用；HTTP 经 GUI 线程发出）。
    // 返回 false = 服务不可用/失败 → 调用方回退 llama-cli 进程路径。
    bool runServerChunk(int gen, int expected, const QString &prompt, int maxTokens,
                        QVector<QString> *lines);
    // 在线 API 通道（worker 线程内调用；HTTP 经 GUI 线程发出）。
    // 返回 false = 未配置/网络/HTTP/解析为空 → 调用方回退本地 Qwen。
    bool runOnlineChunk(int expected, const QString &prompt, int maxTokens,
                        QVector<QString> *lines);
    bool localAvailable() const; // 本地 Qwen 模型 + llama-server/cli 就绪

    QVector<Job> m_queue;
    QVector<InFlight> m_inFlights; // 在途块（GUI 线程维护）
    QString m_cli;    // llama-cli 可执行文件
    QString m_model;  // GGUF 模型
    GenerationGuard m_generation;
    std::shared_ptr<QProcess> m_proc; // 最近派发的 cli 进程（stop 兜底杀）
    // 本轮校对中在线接口已失败 → 余下块直接走本地，避免每块都等一次超时。
    // 下一轮 polishAsync（队列空闲时）重置，网络恢复后可重新尝试在线。
    std::atomic<bool> m_onlineDown{false};
};

#endif // TEXTPOLISHER_H
