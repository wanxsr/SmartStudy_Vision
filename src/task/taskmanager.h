// ===== 批量任务管理器：顺序执行任务队列，不占用主播放器。
//        字幕/断点/静音分别复用 whisperengine / clipdetector / silencedetector 与各数据存储，
//        重活放入 QtConcurrent 后台线程，结果经 invokeMethod 回到 GUI 线程写存储并推进队列。
#ifndef TASKMANAGER_H
#define TASKMANAGER_H

#include <QList>
#include <QObject>
#include <QVector>

#include "subtitletypes.h"
#include "tasktypes.h"

class QProcess;
class SilenceDetector;
class SummaryGenerator;
class ClipLabeler;
class AiClipDetector;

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
    void addTasks(const QStringList &paths, TaskOp op, const QString &arg = QString());
    // 加入当前视频实时字幕的“监视型”任务行：只展示进度，不自动执行、不计入 totalCount。
    // 同一 path 已存在 live 行则更新其说明后返回其 id。
    int addLiveTask(const QString &path, const QString &info);
    // 更新任意任务（含监视型）的状态与说明
    void updateTask(int id, const QString &state, const QString &info);

public slots:
    void start();   // 手动开始（队列非空且空闲时有效）
    void cancel();  // 停止调度：中止当前总结 llama，当前任务完成后不再执行后续任务
    void removeTasks(const QList<int> &ids); // 移除（跳过正在执行的任务；live/Summary 允许移除）
    void clearFinished();                     // 清空已结束的任务行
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
    void finishTask(int id, bool ok, const QString &message,
                    const QString &resultText = QString());
    void setStatus(int id, const QString &state, const QString &info);
    bool hasPendingSubtitleFor(const QString &path) const;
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

    SilenceDetector *m_detector = nullptr;
    SummaryGenerator *m_summaryGen = nullptr; // 内容总结专用（同一时刻至多一个）
    ClipLabeler *m_labeler = nullptr;         // AI 断点打关键词专用（同一时刻至多一个）
    AiClipDetector *m_clipDetector = nullptr; // AI 断点识别专用（同一时刻至多一个）
    QVector<qint64> m_clipStartSnapshot;      // 打标签时的断点 start 序列（回填时对照）
    Q_DISABLE_COPY(TaskManager)
};

#endif // TASKMANAGER_H
