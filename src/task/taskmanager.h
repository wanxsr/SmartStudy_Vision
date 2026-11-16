// ===== 批量任务管理器：顺序执行任务队列，不占用主播放器。
//        字幕/断点分别复用 asrengine / clipdetector 与各数据存储，
//        重活放入 QtConcurrent 后台线程，结果经 invokeMethod 回到 GUI 线程写存储并推进队列。
#ifndef TASKMANAGER_H
#define TASKMANAGER_H

#include <QList>
#include <QMap>
#include <atomic>
#include <functional>
#include <optional>
#include <QObject>
#include <QVector>

#include "segmenter.h"   // ContentSegment（知识卡片管线的分段衔接状态）
#include "subtitletypes.h"
#include "tasktypes.h"
#include "clipstore.h" // 断点结构 Clip（断点检测结果挂起等云端命名）

class QProcess;
class QNetworkReply;
class SummaryGenerator;
class AiClipFinder;
class KnowledgeExtractor;
class CardGenerator;
class FrameOcr;
class TextPolisher;
class SubtitleTranslator;
class AsrEngine;
class MindMapGenerator;
class KeyframePicker;
class QuizGenerator;
class PdfParser;
struct PdfPageText; // 整篇翻译页集（pdfdocstore.h 全型在 cpp）
namespace Remaster {
class Pipeline;
}

class TaskManager : public QObject
{
    Q_OBJECT
public:
    explicit TaskManager(QObject *parent = nullptr);

    // 课程存在性回调（GUI 线程语义）：副本类产物落盘前校验——课程已被移除就
    // 丢弃产物不写回，防迟到的完成事件把已删课程的副本重新写到磁盘
    void setCourseContains(std::function<bool(const QString &)> fn) { m_courseContains = std::move(fn); }

    const QList<TaskItem> &tasks() const { return m_tasks; }
    bool isRunning() const { return m_runningId >= 0; }
    int totalCount() const;
    // 查找某视频的监视型任务 id（找不到返回 -1）。op 缺省查实时字幕行；
    // 实时 AI 优化字幕等新的监视行按 op 区分（同视频可同时有多条监视行）
    int liveTaskId(const QString &path, TaskOp op = TaskOp::Subtitle) const;
    // 时刻↔页码对齐（公开入口）：帧 OCR 文字 × PDF 页文本匹配 → pdf_align 入库。
    // 讲义面板「重新对齐」直接调用；解析任务完成后内部走同一实现
    void runPdfAlignNow(const QString &videoPath, const QString &pdfPath);
    // 单条任务当前状态（找不到返回 nullopt）
    std::optional<TaskState> stateOf(int id) const
    {
        const int idx = taskIndex(id);
        return idx < 0 ? std::nullopt : std::optional<TaskState>(m_tasks.at(idx).state);
    }

    // 加入一组相同类型的任务；队列空闲时自动开始执行。arg 为可选的附加参数
    // （AI 断点识别用它携带用户关键词，空=默认主题切分）；waitOps 为前置等待门
    // （同视频这些操作出队列前本任务不跑，知识链类任务用）。
    // 返回入队结果（实际入队数 + 被跳过的原因计数），供调用方给出界面反馈。
    // 去重规则见 repeatableAfterDone()：同项已在排队/执行中一律跳过；
    // 已完成过的任务默认也跳过，仅断点类/总结/降噪/卡片/知识点/导图允许重跑。
    TaskAddResult addTasks(const QStringList &paths, TaskOp op, const QString &arg = QString(),
                           const QVector<TaskOp> &waitOps = QVector<TaskOp>());
    // 加入当前视频实时工作的“监视型”任务行（实时字幕/实时 AI 优化字幕）：
    // 只展示进度，不自动执行、不计入 totalCount。
    // 同一 (path, op) 已存在 live 行则更新其说明后返回其 id。
    int addLiveTask(const QString &path, const QString &info,
                    TaskOp op = TaskOp::Subtitle);
    // 更新任意任务（含监视型）的状态与说明
    void updateTask(int id, TaskState state, const QString &info);

public slots:
    void start();   // 手动开始（队列非空且空闲时有效）
    void cancelTask(int id); // 取消单条任务：排队的直接移除；正在执行的杀死其所有进度后继续下一任务
    void removeTasks(const QList<int> &ids); // 移除（跳过正在执行的任务；live/Summary 允许移除）
    void clearFinished();                     // 清空已结束的任务行
    // 移除某视频指定类型的全部"已完成"行（含监视行）：用于已判定必须重新执行的场合
    // （如字幕成稿为空但历史行记着"完成"），解开"已完成过不重复加入"的死锁。返回移除条数
    int removeCompletedTasks(const QString &path, TaskOp op);
    // 拖拽排序：把一批排队中任务移动到目标行之前（保持相对顺序；运行中/live 行不可移动）
    void moveTasks(const QList<int> &ids, int targetRow);
    void stopAll();                           // closeEvent 用：无条件中止所有在跑子进程与留队任务

signals:
    void tasksChanged();            // 队列结构变化（增删/清空），视图需整体重载
    void taskChanged(int id);       // 单条任务状态/说明变化
    void runningChanged(bool running);
    void queueFinished(bool cancelled);
    // 单条任务结束（供主窗口据此刷新“若正好是当前播放视频”的字幕视图 / 展示总结结果）
    void taskCompleted(int id, const QString &path, TaskOp op, bool ok,
                       const QString &message, const QString &resultText);
    // 监视型任务被移除（供主窗口据此停掉对应实时识别）
    void liveTaskRemoved(const QString &path);
    // 用户取消 live「优化字幕」监视行（供协调器停 TextPolisher 并清块计数）
    void livePolishCancelRequested(const QString &path);
    // 字幕生成中的流式片段（供主窗口把已识别部分实时叠加到当前播放画面）
    void subtitlePartial(const QString &path);
    // 内容总结的流式片段（已累积到当前的全文，供主窗口边收边显示到总结面板）

private:
    void processNext();
    void runTask(int id);
    void beginSubtitle(const TaskItem &item);
    void beginClip(const TaskItem &item);
    void beginSummary(const TaskItem &item);
    void beginAiClip(const TaskItem &item);
    void beginKnowledge(const TaskItem &item); // 抽取知识点：读总结+断点交云端，结果入知识点库
    void beginCards(const TaskItem &item);   // 生成知识卡片：分段融合→云端逐段产卡→整批替换入库
    void beginMindMap(const TaskItem &item); // 生成思维导图：总结+知识点+卡片+断点 → 云端整理层级导图
    void beginKeyframes(const TaskItem &item); // 挑选关键画面：断点候选帧 → 视觉模型挑 3~5 张+说明 → doc_assets
    void beginQuiz(const TaskItem &item);       // 生成自测题：整片字幕+卡片标题 → 云端问答题 → doc_assets
    // beginCards 后半段：分段就绪后的截帧/生成（时长探测+融合在后台线程，回调回 GUI 进入）
    void beginCardsWithSegments(int id, const QString &path, const QString &arg,
                                const QVector<SegmentFusion::ContentSegment> &segments);
    void proceedCards(); // 卡片管线的抓帧/OCR 就绪后：组帧便签并启动云端生成
    void beginPolish(const TaskItem &item);  // 优化字幕：分块交给 TextPolisher，按块计数推进
    void beginTranslate(const TaskItem &item); // 翻译字幕（双语）：整片分块交云端，译文写回存储
    void beginDenoise(const TaskItem &item); // 生成降噪音频副本（视频流复制，仅处理音轨）
    void beginRemaster(const TaskItem &item); // 生成AI画质副本（离线重制管线：真链增强/时域/超分/插帧）
    void beginParsePdf(const TaskItem &item); // 解析讲义/论文 PDF：文本层+扫描页 OCR → pdf_docs
    void beginPaperTranslateWhole(const TaskItem &item); // 整篇翻译（P1）：逐页云端翻译+术语表持久化
    void ptwNext(); // 整篇翻译推进（术语表→逐页→收尾入知识库）
    void runPolishNext();                   // 提交下一块（GUI 线程）
    void finishTask(int id, bool ok, const QString &message,
                    const QString &resultText = QString());
    // 正在执行的任务被用户取消：状态记“已取消”后继续队列（区别于 fail）
    void finishCancelled(int id, const QString &message);
    void setStatus(int id, TaskState state, const QString &info);
    bool hasPendingSubtitleFor(const QString &path) const;
    // 同视频 waitOps 里任一操作仍有排队/执行中的任务 → 带等待门的任务须继续等
    bool hasPendingOpFor(const QString &path, const QVector<TaskOp> &waitOps) const;
    // 回调守卫：仅当“当前运行任务”确为该类型时返回其 id，否则 -1
    // （单任务取消后的迟到信号不得误伤下一个任务）
    int runningIdIfOp(TaskOp op) const;
    void setRunningItem(int id);
    void abortRest();
    // 把流式片段写回字幕存储并发信号（在 GUI 线程执行）
    void emitSubtitlePartial(const QString &path, QVector<Subtitle::Cue> cues);

    // 子线程里用 ffmpeg 探测媒体时长（字幕生成需要）
    static qint64 fetchDurationMs(const QString &path);

    QList<TaskItem> m_tasks;
    int taskIndex(int id) const;

    int m_nextId = 1;
    int m_runningId = -1;
    int m_done = 0;
    bool m_cancelled = false;
    bool m_taskCancelActive = false; // 单任务取消流程中（区分于整队取消）

    SummaryGenerator *m_summaryGen = nullptr; // 内容总结专用（同一时刻至多一个）
    AiClipFinder *m_clipFinder = nullptr;     // 断点云端识别/命名专用（同一时刻至多一个）
    SubtitleTranslator *m_translator = nullptr; // 翻译字幕专用（2026-11-13 自子项目移植；同一时刻至多一个）
    int m_ptwTaskId = -1;                     // 在跑整篇翻译任务（回调守卫）
    QString m_ptwPath;                        // 当前整篇翻译的 PDF
    QVector<PdfPageText> m_ptwPages;          // 待翻译页（有文本层）
    int m_ptwIndex = 0;                       // 阶段游标（0=术语表，1..N=页）
    QString m_ptwBody;                        // 已产出对照正文
    bool m_ptwCancelled = false;              // 取消标志（页间检查）
    QNetworkReply *m_ptwReply = nullptr;      // 在途请求（页间/取消时 cancelReply）
    int m_ptwGen = 0;                         // 代次（stopAll/取消作废在途回调）
    int m_translateTaskId = -1;               // 在跑翻译任务的 id（回调守卫）
    int m_translateFailedCues = 0;            // 翻译失败保留单语的条数（完成文案如实汇报）
    QVector<Subtitle::Cue> m_translateSnapshot; // 翻译快照（收尾按 start+text 匹配落位，防并发错序）
    KnowledgeExtractor *m_knowledgeExtractor = nullptr; // 知识点抽取专用（同一时刻至多一个）
    CardGenerator *m_cardGen = nullptr;       // 知识卡片生成专用（同一时刻至多一个）
    MindMapGenerator *m_mindMapGen = nullptr; // 思维导图生成专用（同一时刻至多一个）
    KeyframePicker *m_keyframePicker = nullptr; // 关键画面挑选专用（同一时刻至多一个）
    QuizGenerator *m_quizGen = nullptr;         // 自测题生成专用（同一时刻至多一个）
    QVector<QPair<qint64, QString>> m_kfCandidates; // 在跑挑选任务的候选帧（完成回调按下标取）
    QString m_mindMapSrcHash;                 // 在跑导图任务的材料指纹（完成时随根节点入库）
    FrameOcr *m_frameOcr = nullptr;           // 断点帧画面文字识别专用（同一时刻至多一个）
    // 卡片管线的"抓帧→OCR→生成"三段异步衔接状态（同一时刻至多一个 Cards 任务在跑）
    QVector<SegmentFusion::ContentSegment> m_cardSegments;
    QVector<QPair<qint64, QString>> m_cardFrames;   // 抓到的帧 {断点时间ms, jpg}
    QMap<qint64, QString> m_cardOcrTexts;           // 帧 OCR 文本（缓存命中+新识别合并）
    TextPolisher *m_polisher = nullptr;       // 优化字幕专用（与主窗口实时校对的实例分开）
    QProcess *m_denoiseProc = nullptr;        // 降噪音频生成进程（取消/收尾用）
    Remaster::Pipeline *m_remasterPipe = nullptr; // AI画质副本管线（取消/收尾用）
    PdfParser *m_pdfParser = nullptr;         // PDF 解析专用（同一时刻至多一个）
    int m_pdfTaskId = -1;                     // 在跑解析任务的 id（回调守卫）
    QString m_pdfVideoPath;                   // 在跑解析任务的关联视频（对齐/purge 守卫用）
    QString m_pdfPath;                        // 在跑解析任务的 PDF 路径（回调守卫用）
    bool m_pdfGlobal = false;                 // 全局文献模式（无视频绑定：跳过对齐与课程守卫）
    std::function<bool(const QString &)> m_courseContains; // 课程存在性（副本落盘守卫）
    int m_remasterId = -1;                    // 在跑 Remaster 任务的 id（回调守卫）
    AsrEngine *m_subEngine = nullptr;       // 正在执行的批量识别引擎（cancelTask 杀进度用）
    std::atomic<bool> m_subCancelRequested{false}; // 识别任务取消已请求（引擎入口会重置自身标志，须另记）
    // m_clipFinder 单实例复用，但它有两条线（自动识别 / 给本地检测结果起名）：
    // finished/failed 回调要按当前跑的线分派，起名线还要把本地断点挂起等标签回来。
    enum class ClipAiStage { Idle, AutoDetect, LabelLocal };
    ClipAiStage m_clipAiStage = ClipAiStage::Idle;
    QVector<Clip> m_pendingLocalClips;        // 起名线挂起的本地检测结果
    Clip::Type m_pendingLocalType = Clip::Manual;
    // 优化字幕任务的分块推进状态
    QVector<QVector<Subtitle::Cue>> m_polishQueue;
    int m_polishTaskId = -1;
    int m_polishCueCount = 0;
    int m_polishBlockDone = 0;
    int m_polishBlockTotal = 0;
    int m_polishChangedCount = 0; // 累计实际采纳的修正行数（完成文案如实汇报用）
    Q_DISABLE_COPY(TaskManager)
};

#endif // TASKMANAGER_H
