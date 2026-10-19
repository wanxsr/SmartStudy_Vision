// ===== 字幕协调器：字幕「识别 → 校对 → 已保存」状态机的独立控制器。
//        从 mainwindow 拆出（原 mainwindow 因此膨胀为 2500+ 行 God Object）。
//        协调器不持有任何控件：界面反馈经 notifyUser 信号、播放器/课程列表访问经
//        Context 注入的 std::function，方便脱离 UI 单测与后续复用。
#ifndef SUBTITLECOORDINATOR_H
#define SUBTITLECOORDINATOR_H

#include <QElapsedTimer>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QString>
#include <functional>

#include "tasktypes.h"

class LiveSubtitleController;
class TaskManager;
class TextPolisher;

class SubtitleCoordinator : public QObject
{
    Q_OBJECT
public:
    // 宿主（主窗口）注入的访问点。协调器只依赖这些能力，不依赖 QWidget。
    struct Context
    {
        std::function<QString()> currentVideoPath;  // 播放器当前视频（空=无）
        std::function<qint64()> playheadMs;         // 当前播放头（实时识别锚点）
        std::function<qint64()> mediaDurationMs;    // 当前媒体时长
        std::function<bool()> subtitlesEnabled;     // 播放器字幕开关
        std::function<bool(const QString &)> courseContains; // 课程归属守卫（防已删视频被迟到事件复活）
        // 模型不一致时询问是否用新模型覆盖重生成（旧模型, 新模型 → 用户是否同意）
        std::function<bool(const QString &, const QString &)> confirmModelSwitch;
        // 模型覆盖重生成清掉旧字幕后：宿主清理画面叠加与编辑器展示
        std::function<void(const QString &)> onModelWipe;
        // 统一入队入口（MainWindow::enqueueTasks），反馈文案由主窗口处理
        std::function<int(const QStringList &, TaskOp, const QString &, bool)> enqueue;
    };

    explicit SubtitleCoordinator(Context ctx, TaskManager *taskMgr,
                                 LiveSubtitleController *liveSub, QObject *parent = nullptr);

    // ---- 主窗口入口 ----
    void handleMediaLoaded(const QString &path, qint64 durationMs, qint64 resumePosMs);
    void startSubtitleGeneration(const QString &path, bool quiet = false);
    void ensureCachedSubtitles(const QString &path); // 磁盘成稿装载（内存优先）
    void onCuesUpdated(const QString &path);          // 实时识别出字 → 部分进度节流落盘(20s)
    void persistActiveProgress(const QString &path);  // 关窗时实时识别在跑 → 立即落盘部分进度

    // ---- 实时识别/校对回调（主窗口接线到这些槽） ----
    void onLiveStateChanged(const QString &info);
    void onRecognitionComplete(const QString &path);
    void onRecognitionFailed(const QString &path, const QString &reason);
    void onPolished(const QString &path);
    void onChunkFinished(const QString &path, int changed = 0);

    // ---- 供主窗口其余流程使用 ----
    bool polishUsable() const; // 手动 AI 优化可用（1.5B 模型 + 本地推理通道就绪）
    void polishSubtitles(const QString &path); // 手动触发整片校对（可重复调用）
    void persistSubtitles(const QString &path);
    void cancelPolishFor(const QString &path); // 移除课程：丢弃该视频排队/在跑校对块
    void shutdownPolish() const;               // 关窗：停校对（杀 llama 进程+清排队块）

signals:
    void notifyUser(const QString &message, int timeoutMs); // → 主窗口状态栏
    // 校对写回字幕存储后通知宿主刷新画面/编辑器（否则存储已变、屏幕仍是旧文本）
    void subtitlesChanged(const QString &path);

private:
    void queueSubtitleGeneration(const QString &path, bool quiet);
    // queueSubtitleGeneration 的后半段：音频轨后台预检确认后回 GUI 线程继续
    void queueSubtitleGenerationChecked(const QString &path, bool quiet);
    void startRecognitionForMedia(const QString &path, qint64 dur, qint64 resumePos, bool hasCues);
    void ensureLiveSubtitleTask();
    // 模拟引擎运行警示：mock 输出的是固定演示句而非真实转写，字幕“看着不对”的
    // 最常见原因就是引擎被切在模拟档——开识别前明确告知（Logger + 状态栏）
    void warnIfMockEngine();

    Context m_ctx;
    TaskManager *m_taskMgr = nullptr;
    LiveSubtitleController *m_liveSub = nullptr;
    TextPolisher *m_polisher = nullptr;

    QSet<QString> m_failedAsrPaths;          // 本会话整片零字幕：不再自动重试（手动仍允许）
    QMap<QString, int> m_polishPendingCount; // 实时校对按块计数（归零=优化完毕→已保存）
    QMap<QString, int> m_polishChunkTotal;   // 实时校对总块数（任务队列监视行显示 n/total）
    QMap<QString, int> m_polishChangedSum;   // 实时校对累计修正行数（完成文案如实汇报）
    quint64 m_audioProbeGen = 0;             // 无音频轨后台预检的代次（换片作废迟到结果）
    QString m_liveTaskPath;                  // 当前实时字幕在队列里的监视行对应视频
    QElapsedTimer m_partialPersistClock;     // 部分进度落盘节流（20s）
};

#endif // SUBTITLECOORDINATOR_H
