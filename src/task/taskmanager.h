// ===== 批量任务管理器：顺序执行任务队列，不占用主播放器。
//        字幕/断点/静音分别复用 whisperengine / clipdetector / silencedetector 与各数据存储，
//        重活放入 QtConcurrent 后台线程，结果经 invokeMethod 回到 GUI 线程写存储并推进队列。
#ifndef TASKMANAGER_H
#define TASKMANAGER_H

#include <QList>
#include <atomic>
#include <QObject>
#include <QVector>

#include "subtitletypes.h"
#include "tasktypes.h"

class QProcess;
class SilenceDetector;
class SummaryGenerator;
class ClipLabeler;
class AiClipDetector;
class TextPolisher;
class WhisperEngine;

class TaskManager : public QObject
{
    Q_OBJECT
public:
    explicit TaskManager(QObject *parent = nullptr);

    const QList<TaskItem> &tasks() const { return m_tasks; }
    bool isRunning() const { return m_runningId >= 0; }
    int doneCount() const { return m_done; }
    int totalCount() const;
    // 查找某视频的监视型任务 id（找不到返回 -1）
    int liveTaskId(const QString &path) const;
    // 单条任务当前状态（找不到返回空串）
    QString stateOf(int id) const
    {
        const int idx = taskIndex(id);
        return idx < 0 ? QString() : m_tasks.at(idx).state;
    }

    // 加入一组相同类型的任务；队列空闲时自动开始执行。arg 为可选的附加参数
    // （AI 断点识别用它携带用户关键词，空=默认主题切分）。
    // 加入「识别字幕」时同时成对排一条「优化字幕」任务（识别完成才执行）。
    void addTasks(const QStringList &paths, TaskOp op, const QString &arg = QString());
    // 加入当前视频实时字幕的“监视型”任务行：只展示进度，不自动执行、不计入 totalCount。
    // 同一 path 已存在 live 行则更新其说明后返回其 id。
    int addLiveTask(const QString &path, const QString &info);
    // 更新任意任务（含监视型）的状态与说明
    void updateTask(int id, const QString &state, const QString &info);

public slots:
    void start();   // 手动开始（队列非空且空闲时有效）
    void cancel();  // 停止调度：中止当前总结 llama，当前任务完成后不再执行后续任务（closeEvent 用 stopAll）
    void cancelTask(int id); // 取消单条任务：排队的直接移除；正在执行的杀死其所有进度后继续下一任务
    void removeTasks(const QList<int> &ids); // 移除（跳过正在执行的任务；live/Summary 允许移除）
    void clearFinished();                     // 清空已结束的任务行
    // 拖拽排序：把一批排队中任务移动到目标行之前（保持相对顺序；运行中/live 行不可移动）
    void moveTasks(const QList<int> &ids, int targetRow);
    void stopAll();                           // closeEvent 用：无条件中止所有在跑子进程与留队任务

signals:
    void tasksChanged();            // 队列结构变化（增删/清空），视图需整体重载
    void taskChanged(int id);       // 单条任务状态/说明变化
    void runningChanged(bool running);
    void queueFinished(bool cancelled);
    void logMessage(const QString &text);
    // 单条任务结束（供主窗口据此刷新“若正好是当前播放视频”的字幕视图 / 展示总结结果）
    void taskCompleted(int id, const QString &path, TaskOp op, bool ok,
                       const QString &message, const QString &resultText);
    // 监视型任务被移除（供主窗口据此停掉对应实时识别）
    void liveTaskRemoved(const QString &path);
    // 字幕生成中的流式片段（供主窗口把已识别部分实时叠加到当前播放画面）
    void subtitlePartial(const QString &path);

private:
    void processNext();
    void runTask(int id);
    void beginSubtitle(const TaskItem &item);
    void beginSilence(const TaskItem &item);
    void beginClip(const TaskItem &item);
    void beginSummary(const TaskItem &item);
    void beginClipLabel(const TaskItem &item);
    void beginAiDetect(const TaskItem &item);
    void beginPolish(const TaskItem &item);  // 优化字幕：分块交给 TextPolisher，按块计数推进
    void beginDenoise(const TaskItem &item); // 生成降噪音频副本（视频流复制，仅处理音轨）
    void runPolishNext();                   // 提交下一块（GUI 线程）
    void finishTask(int id, bool ok, const QString &message,
                    const QString &resultText = QString());
    // 正在执行的任务被用户取消：状态记“已取消”后继续队列（区别于 fail）
    void finishCancelled(int id, const QString &message);
    void setStatus(int id, const QString &state, const QString &info);
    bool hasPendingSubtitleFor(const QString &path) const;
    // 回调守卫：仅当“当前运行任务”确为该类型时返回其 id，否则 -1
    // （单任务取消后的迟到信号不得误伤下一个任务）
    int runningIdIfOp(TaskOp op) const;
    bool polishAvailable() const;             // 自动优化条件：设置开关 + 1.5B 模型就绪
    bool hasQueuedPolishFor(const QString &path) const;
    void removePolishSiblings(const QString &path); // 识别被取消 → 配对的优化任务一并移除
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

    SilenceDetector *m_detector = nullptr;
    SummaryGenerator *m_summaryGen = nullptr; // 内容总结专用（同一时刻至多一个）
    ClipLabeler *m_labeler = nullptr;         // AI 断点打关键词专用（同一时刻至多一个）
    AiClipDetector *m_clipDetector = nullptr; // AI 断点识别专用（同一时刻至多一个）
    TextPolisher *m_polisher = nullptr;       // 优化字幕专用（与主窗口实时校对的实例分开）
    QProcess *m_denoiseProc = nullptr;        // 降噪音频生成进程（取消/收尾用）
    WhisperEngine *m_subEngine = nullptr;     // 正在执行的批量识别引擎（cancelTask 杀进度用）
    std::atomic<bool> m_subCancelRequested{false}; // 识别任务取消已请求（引擎入口会重置自身标志，须另记）
    // 优化字幕任务的分块推进状态
    QVector<QVector<Subtitle::Cue>> m_polishQueue;
    int m_polishTaskId = -1;
    int m_polishCueCount = 0;
    int m_polishBlockDone = 0;
    int m_polishBlockTotal = 0;
    QVector<qint64> m_clipStartSnapshot;      // 打标签时的断点 start 序列（回填时对照）
    Q_DISABLE_COPY(TaskManager)
};

#endif // TASKMANAGER_H
