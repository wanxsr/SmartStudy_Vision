// ===== AI 字幕校对器：把 ASR 粗识别文本交给本地 LLM(llama.cpp) 纠错，再写回字幕库。
//        策略：先显示粗识别文本保证"边看边出"，校对在后台异步完成，按行号一一对应
//        原位替换文本(不动时间轴)；行数对不上则整批保留原文，绝不改写语义。
#ifndef TEXTPOLISHER_H
#define TEXTPOLISHER_H

#include "generationguard.h"
#include "subtitletypes.h"

#include <QVector>
#include <memory>

class QProcess;

class TextPolisher : public QObject
{
    Q_OBJECT
public:
    explicit TextPolisher(QObject *parent = nullptr);
    ~TextPolisher() override;

    // 模型与推理通道（常驻 llama-server 优先，回退 llama-cli）是否就绪（不就绪时 polishAsync 直接跳过）
    bool available() const;
    // 校对一批字幕（异步排队，顺序执行；完成后写回 SubtitleStore 并发 polished）
    void polishAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues);
    // 只取消某个视频的校对（排队块丢弃；在跑的块结果作废），其他视频不受影响
    void cancelFor(const QString &videoPath);
    // 清空队列；当前正在跑的窗口结果作废
    void stop();

signals:
    void polished(const QString &videoPath); // 校对结果已写回存储
    // 每块校对流程结束（无论成功/行对齐失败都会发；被 stop/cancelFor 作废的不发）。
    // 供任务队列按块计数推进“优化字幕”任务。
    void chunkFinished(const QString &videoPath);

private:
    struct Job
    {
        QString path;
        QVector<Subtitle::Cue> cues;
    };
    void processQueue();
    void finishJob(int gen, const Job &job, const QVector<QString> &lines);
    // 本地 llama-server 通道（worker 线程内调用；HTTP 经 GUI 线程发出）。
    // 返回 false = 服务不可用/失败 → 调用方回退 llama-cli 进程路径。
    bool runServerChunk(int gen, int expected, const QString &prompt, int maxTokens,
                        QVector<QString> *lines);

    QVector<Job> m_queue;
    bool m_busy = false;
    QString m_currentPath; // 在跑块所属的视频（cancelFor 判断是否需要作废当前代次）
    QString m_cli;    // llama-cli 可执行文件
    QString m_model;  // GGUF 模型
    GenerationGuard m_generation;
    std::shared_ptr<QProcess> m_proc; // 当前进程（供取消）
};

#endif // TEXTPOLISHER_H
