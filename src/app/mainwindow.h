// ===== 主窗口：组装菜单/工具栏/状态栏与分栏布局，串联播放、课程、字幕、断点、静音各模块的信号与入口。
#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QMap>

#include "silencestore.h"
#include "subtitletypes.h"
#include "tasktypes.h"

class QAction;
class QMenu;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTimer;
class QWidget;
class ClipListPanel;
class ClipManagerWidget;
class CourseListView;
class LiveSubtitleController;
class SilenceDetector;
class TextPolisher;
class VideoSummaryWidget;
class SilencePanelWidget;
class SubtitleEditorWidget;
class TaskManager;
class TaskQueuePanel;
class VideoPlayerWidget;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    VideoPlayerWidget *videoPlayer() const { return m_playerWidget; }
    CourseListView *courseList() const { return m_courseList; }

public slots:
    void showStatusMessage(const QString &message, int timeoutMs = 5000);

protected:
    void closeEvent(QCloseEvent *event) override; // 退出前统一补杀外部进程

private:
    void setupCentralLayout();
    void buildMenus();
    void buildToolBar();
    void buildStatusBar();
    void wireLogger();
    void wireActions();
    void wireCourseSignals();
    void wireSubtitleSignals();
    void wireClipSignals();
    void wireSilenceSignals();
    void wireTaskSignals();

    // 课程 / 播放 行为（打开与批量导入合一）
    void chooseOpenVideo();
    void openMediaPath(const QString &path);
    void handleCourseAction(const QString &path, const QString &op);
    // 移除课程：清掉与该视频相关的一切数据（任务队列/实时识别/校对/字幕/断点/静音/
    // 观看历史/最近列表/音频缓存/降噪副本/字幕磁盘缓存），列表项本身也一并移除
    void purgeVideoData(const QString &path);
    void addToRecentList(const QString &path);
    void rebuildRecentMenu();

    // 观看历史：节流写位置、续播跳转、课程列表“播过”标记、文件缺失提示
    void onHistorySaveTick();
    void flushHistory();
    void refreshCoursePlayedMark(const QString &path);
    void restoreHistoryCourses(); // 启动时把历史记录铺进课程列表

    // 字幕：当前片实时识别，其他片与任务队列一致整段语音生成
    void syncSubtitlesFor(const QString &path);
    // 把内存字幕+模型标记固化到磁盘缓存；仅限课程列表内的视频（防已移除视频被“复活”）
    void persistSubtitles(const QString &path);
    void applySubtitleSettings(); // 从设置读文字颜色/字号并应用到播放器
    void startSubtitleGeneration(const QString &path, bool quiet = false);    // 字幕生成入口（当前片实时/其他片入队）
    void queueSubtitleGeneration(const QString &path, bool quiet = false);   // 当前片→实时；其他片→任务队列整段
    void onSubtitleToggleRequested(bool enabled);

    // 断点
    void syncClipsFor(const QString &path);
    void rebuildClipMarkers(const QString &path);
    void addManualClip();
    void runClipKeywords(const QString &path, const QString &keywordText);
    void detectClipKeywords(const QString &keywordText);
    void enqueueClipAiLabel(const QString &path); // 面板「AI 打关键词」→ 队列任务
    bool aiLabelAvailable() const;                // 校对模型(1.5B)可用 → 可 AI 打关键词
    bool aiDetectAvailable() const;               // 总结模型(7B)可用 → 可 AI 断点识别
    void handleClipJump(qint64 ms);
    void onSceneClipCandidate(qint64 ms);
    void jumpToClip(bool next);

    // M6 批量任务
    void enqueueCourseSelection(TaskOp op);
    void enqueueCurrentVideo(TaskOp op);
    void onBatchTaskCompleted(int id, const QString &path, TaskOp op, bool ok,
                              const QString &message, const QString &resultText);
    // 实时字幕识别在任务队列里的监视行（当前片识别开始后调用）
    void ensureLiveSubtitleTask();

    // M7 导出 / 设置 / 帮助
    void exportVideo();
    void openSettings(int page = 0);
    void openHelp();

    // M5 静音 / 增强
    void syncSilenceFor(const QString &path);
    void updatePlayerSilenceRegions(const QString &path);
    void startSilenceDetection(const QString &path);
    void onSilenceSkipToggle(bool on);
    void revertSmartSilenceToggle(); // 关闭面板与菜单的“自动去静音”开关
    void onSilenceDetectionFinished(const QString &path, const QVector<SilenceRange> &ranges,
                                    bool cancelled, const QString &error);
    void updateStatusBadge();

    QWidget *makePlaceholder(const QString &objectName, const QString &text) const;
    QAction *registerAction(const QString &name, QAction *action);
    QAction *action(const QString &name) const;

    void appendLogLine(int level, const QString &timestamp, const QString &message);

    // 任务队列互斥：某片是否有排队中/执行中的队列任务（有则禁止入队/禁止切到它播放）
    bool hasActiveTaskFor(const QString &path) const;

    QSplitter *m_verticalSplit = nullptr;
    QSplitter *m_horizontalSplit = nullptr;
    QWidget *m_videoArea = nullptr;
    QTabWidget *m_rightTabs = nullptr;
    QTabWidget *m_bottomTabs = nullptr;
    QPlainTextEdit *m_logEdit = nullptr;

    VideoPlayerWidget *m_playerWidget = nullptr;
    CourseListView *m_courseList = nullptr;
    SubtitleEditorWidget *m_subtitleEditor = nullptr;
    ClipManagerWidget *m_clipMgr = nullptr;
    ClipListPanel *m_clipPanel = nullptr;
    SilencePanelWidget *m_silencePanel = nullptr;
    SilenceDetector *m_silenceDetector = nullptr;
    TaskManager *m_taskMgr = nullptr;
    TaskQueuePanel *m_taskQueuePanel = nullptr;
    LiveSubtitleController *m_liveSub = nullptr;
    TextPolisher *m_polisher = nullptr;   // 字幕 LLM 校对（整片识别完毕后分块后台）
    VideoSummaryWidget *m_summaryWidget = nullptr; // 内容总结（本地 LLM）
    void polishSubtitles(const QString &path); // 取该视频全片字幕分块交给校对器
    bool m_silenceBusy = false;
    bool m_autoSkipPending = false; // 开启自动去静音时等待自动分析结果后再启用
    QMenu *m_recentMenu = nullptr;
    QStringList m_recentPaths;

    // 观看历史 / 续播状态
    QTimer *m_historySaveTimer = nullptr; // 播放位置节流写入（1s）
    QString m_pendingResumePath;          // 待续播路径（mediaLoaded 时消费）
    qint64 m_pendingResumePos = 0;

    QString m_liveTaskPath;               // 当前片实时字幕在队列里的监视行对应的视频
    QMap<QString, QAction *> m_actions;
};

#endif // MAINWINDOW_H
