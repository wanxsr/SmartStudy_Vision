// ===== 答疑代理（设计文档模块 6）：用户就当前视频自由提问，先本地检索相关材料
//        （知识点库 + 知识卡片 + 字幕词面匹配的时间窗），再交给云端 LLM 流式作答，
//        答案要求带 [HH:MM:SS] 时间引用（面板里可点击跳转）。
//        答疑卡（问题+答案）由主窗口在 finished 后写入 CardStore，本类只管检索与作答。
//        离线降级：available()=已配 Key；未配 Key 由调用方在入口拦截并提示"需要网络连接"。
#ifndef QAAGENT_H
#define QAAGENT_H

#include "subtitletypes.h"

#include <QHash>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <memory>

class QNetworkReply;
template <typename T> class QFutureWatcher;

// 问句 → 检索词（纯函数，命名空间暴露供离线自测抽取真实实现）：
// 标点切分后按中文功能词（疑问词/虚词/口语动词）二次切分，只留 ≥2 字的内容词。
// 没有本地分词，词面匹配靠"切得碎"提高命中率；全被切光时回退标点切分结果。
namespace QaTerms {
QStringList splitTerms(const QString &question);
// 搜索回退切词（宽松版）：字幕搜索整词无命中时拆开再搜。与 splitTerms 的差别是
// 保留单字内容词——学科主体常是单字（"栈的应用"的"栈"），严格版丢掉就搜不到。
QStringList splitSearchTerms(const QString &text);
}

// 提炼分块（纯函数，命名空间暴露供离线自测抽取真实实现）：
// 超长视频的全片字幕按字符预算切成连续段，逐段提炼后按时间合并——
// 旧实现单请求 12000 字截断，1 小时以上的课后半段条目全丢。
namespace QaExtract {
// 全片字幕按 budget 字符切成连续段（cue 边界切分，段内时间有序；单句超预算自成一段）
QVector<QString> splitTranscriptChunks(const QVector<Subtitle::Cue> &cues, int budget);
// 从模型输出解析"[MM:SS]/[H:MM:SS]/【…】 文字"条目（无时间戳的行忽略；时间取行首第一个）
QVector<QPair<qint64, QString>> parseTimedItems(const QString &text);
// 合并多路提炼输出：按时间排序（稳定，同刻保源序）、同文全片去重只留最早一条
// （只比文字，忽略空白与标点——常驻板书会被多张采样帧重复报告）；全部无条目时
// 回传第一份非空原文（模型的"材料不足"说明要能到达用户）
QString mergeTimedItems(const QVector<QString> &outputs);
}

// 视觉扫帧采样（纯函数，命名空间暴露供离线自测抽取真实实现）：
// 板书/幻灯片上的题目字幕里没有，提炼需采样画面交给视觉模型识别。
namespace QaScan {
// horizonMs 内等间隔取样（帧数封顶 maxFrames，间隔不小于 minIntervalMs，
// 取样点取每窗中点避开片段切换边界）：interval = max(min, ceil(horizon/maxFrames))，
// 长视频帧数封顶后自动拉开间隔，采样始终铺满全片而非只扫开头
QVector<qint64> sampleTimestamps(qint64 horizonMs, int maxFrames, qint64 minIntervalMs);
}

class QaAgent : public QObject
{
    Q_OBJECT
public:
    explicit QaAgent(QObject *parent = nullptr);
    ~QaAgent() override;

    bool available() const; // 已配在线 API Key 即就绪
    bool busy() const { return m_busy; } // 是否有提问在途（AI 助手提问前防重入用）

    // 就某视频提问；positionMs 为提问时的播放位置（答疑卡的时间戳）
    void askAsync(const QString &videoPath, const QString &question, qint64 positionMs);
    void stop();

signals:
    void stateChanged(const QString &info);
    // 流式增量：已累积到当前的答案全文（节流由 LlmUtils 消费端自定；这里每增量都发）
    void partial(const QString &videoPath, const QString &answerSoFar);
    void finished(const QString &videoPath, const QString &question, const QString &answer);
    void failed(const QString &videoPath, const QString &reason);

private:
    // 组检索材料（字幕选段/知识文档/讲义页）。普通答疑：词面打捞相关段落。
    QString retrieve(const QString &videoPath, const QStringList &terms,
                     qint64 positionMs) const;
    // 讲义/论文检索（第三材料源）：关联 PDF 的逐页文本词面命中（页码随行，供 [页 N] 锚点）
    QString retrieveHandouts(const QString &videoPath, const QStringList &terms) const;
    // 知识文档检索（documents 表词面命中，双层架构新源；替代旧知识点/卡片容器）
    QString retrieveDocuments(const QString &videoPath, const QStringList &terms) const;
    QString typeLabelOf(const QString &type) const; // 文档类型 → 中文徽章（材料行用）

    // ---- 提炼多路任务（分块字幕 + 视觉扫帧批次，见 askAsync 的 extract 分支）----
    struct VisionBatch
    {
        QVector<qint64> times; // 每帧的采样时刻 ms（与 jpgs 一一对应）
        QStringList jpgs;
    };
    void startFrameScan(qint64 horizonMs); // 线程池抓采样帧 → 视觉批次入待跑队列
    void startExtractJobs();               // 按并发上限发射待跑任务（字幕段/视觉批次）
    void launchTextChunk(int chunkIndex);
    void launchVisionBatch(int batchIndex);
    // 限流（429）自动退避：每任务最多重试一次（15 秒后重发）。返回 true=已安排重试，
    // 调用方不再把该任务计入失败。连续提问/多段并发的请求突增是免费 Key 限流主因；
    // 分钟级持续限流重试也过不去，仍会明确报错。
    bool tryRetryJob(bool isText, int index, const QString &reason);
    // 重发等待：并发闸满则指数退避（3s→6s→…封顶 60s），闸开才真正 launch
    void fireRetryLater(bool isText, int index, int gen, int delayMs);
    void onExtractJobDone(bool isText, const QString &out, bool ok, const QString &failReason);
    void abortExtractJobs(const QString &reason); // 字幕段失败 → 整体失败（画面批次可缺）
    void maybeMergeAndFinish();
    void updateExtractStatus();
    QString scanDirFor(const QString &video) const; // 扫帧缓存目录（720 宽，独立于嵌图 480 缓存）

    QString m_path;
    QString m_question;
    bool m_busy = false;
    // shared_ptr 承载：线程池里的扫帧 lambda 按值捕获它，QaAgent 先亡也能安全读代次
    //（裸 this 解引用在析构竞态下是 UAF——2026-10-13 实审修复）
    std::shared_ptr<std::atomic<int>> m_generation{std::make_shared<std::atomic<int>>(0)};
    QNetworkReply *m_reply = nullptr; // 单请求路径（普通答疑/单段提炼快路径）

    // 提炼多路状态（仅 extract 模式；stop() 统一作废）
    struct ScanCacheEntry
    {
        qint64 horizonMs = 0; // 采样覆盖（字幕末尾，±2s 容差）
        qint64 fileSize = 0;  // 视频文件新鲜度（换内容不换路径时旧笔记不得复用）
        qint64 fileMtime = 0;
        QString notes; // 各视觉批次原始输出合并
    };
    QVector<QString> m_chunkMaterials;       // 各字幕段的提示词材料（首段含知识点/卡片）
    QVector<VisionBatch> m_visionBatches;    // 待跑/在跑的视觉批次
    int m_textDone = 0;
    int m_textTotal = 0;
    int m_visionDone = 0;
    int m_visionTotal = 0;
    int m_inFlight = 0;
    bool m_scanPending = false;              // 抓帧在途（完成条件要等它落定）
    QVector<QString> m_textOutputs;          // 字幕段原始输出（成功才有）
    QVector<QString> m_visionOutputs;        // 视觉批次原始输出（成功才有）＋缓存命中的笔记
    int m_nextChunk = 0;                     // 待发射字幕段游标
    int m_nextBatch = 0;                     // 待发射视觉批次游标
    QSet<int> m_textRetried;                 // 已安排 429 重试的字幕段
    QSet<int> m_batchRetried;                // 已安排 429 重试的视觉批次（按下标）
    qint64 m_scanHorizonMs = 0;              // 本次扫帧的时间覆盖（字幕末尾）
    QSet<QNetworkReply *> m_replies;         // 多路在途请求（单路径用 m_reply）
    QFutureWatcher<QString> *m_scanWatcher = nullptr;
    // 视觉笔记缓存：视频 → 采样覆盖+文件指纹+各批次合并笔记。同视频重复提炼免重扫
    // （帧有磁盘缓存，但视觉请求本身仍要十几秒）。覆盖时长 ±2s 内且文件 size/mtime
    // 未变才视为有效——换内容不换路径的视频（重新导出/另存同名）旧笔记必须作废。
    QHash<QString, ScanCacheEntry> m_scanNotesCache;
};

#endif // QAAGENT_H
