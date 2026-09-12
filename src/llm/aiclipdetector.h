// ===== AI 断点识别器：把整片字幕（可带用户关键词）交给本地 LLM(校对模型 1.5B) 分析，
//        输出"主题段落起点"断点（每个带主题关键词标签）。
//        用户给了关键词 → 按关键词找相关段落；没给 → 默认按主题切分。
//        字幕转写成全局编号行，按块串行跑 llama-cli 单轮，各块候选（全局行号→时间）
//        合并后按时间去重，finished 返回 (startMs, label) 列表。
#ifndef AICLIPDETECTOR_H
#define AICLIPDETECTOR_H

#include "subtitletypes.h"

#include <QObject>
#include <QPair>
#include <QString>
#include <QVector>
#include <atomic>
#include <memory>

class QProcess;

class AiClipDetector : public QObject
{
    Q_OBJECT
public:
    explicit AiClipDetector(QObject *parent = nullptr);
    ~AiClipDetector() override;

    // llama-cli + 校对模型是否齐备
    bool available() const;

    // 分析字幕并产出断点；keywords 为空=默认主题切分，非空=按关键词找相关段落
    void detectAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                     const QString &keywords);
    // 清空队列；当前在跑的结果作废
    void stop();

signals:
    void finished(const QString &videoPath, const QVector<QPair<qint64, QString>> &boundaries);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info);

private:
    struct Job {
        QString path;
        QString keywords;
        QVector<Subtitle::Cue> cues;
        QVector<QPair<int, int>> chunkRanges; // 每块 [起点行号索引, 行数]
    };
    struct Ctx {
        QVector<QPair<qint64, QString>> boundaries;
    };
    void processQueue();
    void runNextChunk(int gen, const Job &job, const QStringList &lines, int chunk,
                      const std::shared_ptr<Ctx> &ctx);
    void abortJob(int gen, const Job &job); // 模型启动/运行失败（如内存不足）→ 整个任务失败
    void finishJob(int gen, const Job &job, const std::shared_ptr<Ctx> &ctx);

    QVector<Job> m_queue;
    bool m_busy = false;
    QString m_cli;
    QString m_model;
    std::atomic<int> m_generation{0};
    std::shared_ptr<QProcess> m_proc;
};

#endif // AICLIPDETECTOR_H