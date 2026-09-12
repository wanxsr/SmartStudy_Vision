// ===== 断点关键词生成器：把每个断点的段文本交给本地 LLM(llama.cpp, 校对模型 1.5B)
//        提取 2~4 个关键词短语（行号一一对应），替换段落断点的"首句字幕"标签。
//        断点按 ≤15 个/批 分块，串行跑 llama-cli 单轮；解析失败批次的断点保留原标签、
//        继续其余批次；finished 返回与入参顺序一致的关键词标签清单。
#ifndef CLIPLABELER_H
#define CLIPLABELER_H

#include <QObject>
#include <QPair>
#include <QString>
#include <QVector>
#include <atomic>
#include <memory>

class QProcess;

class ClipLabeler : public QObject
{
    Q_OBJECT
public:
    explicit ClipLabeler(QObject *parent = nullptr);
    ~ClipLabeler() override;

    // llama-cli + 校对模型是否齐备
    bool available() const;

    // 给一批断点打关键词：ranges[i] 为断点区间(毫秒, end<=start 表示无范围)、texts[i] 为段文本。
    // 只传非空段文本的断点，返回标签与入参一一对应。
    void labelAsync(const QString &videoPath,
                    const QVector<QPair<qint64, qint64>> &ranges,
                    const QVector<QString> &texts);
    // 清空队列；当前在跑的批次结果作废
    void stop();

signals:
    void finished(const QString &videoPath, const QVector<QString> &labels);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info);

private:
    struct Job {
        QString path;
        QVector<QPair<qint64, qint64>> ranges;
        QVector<QString> texts;
    };
    struct Ctx {
        QVector<QString> labels;
        int done = 0;
        bool anyFail = false;
    };
    void processQueue();
    void runNextChunk(int gen, const Job &job, int from, const std::shared_ptr<Ctx> &ctx);
    void finishJob(int gen, const Job &job, const std::shared_ptr<Ctx> &ctx);

    QVector<Job> m_queue;
    bool m_busy = false;
    QString m_cli;   // llama-cli 可执行文件
    QString m_model; // 校对 GGUF 模型
    std::atomic<int> m_generation{0};
    std::shared_ptr<QProcess> m_proc;
};

#endif // CLIPLABELER_H