// ===== 主窗口：组装菜单/工具栏/状态栏与分栏布局，串联播放、课程、字幕、断点各模块的信号与入口。
#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QElapsedTimer>
#include <QHash>
#include <QMainWindow>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <atomic>

#include "knowledgeagent.h" // AI 助手指令结构（AgentCommand）作为成员函数参数
#include "literaturefinder.h"
#include "bibexporter.h" // PaperInfo（文献检索结果集，对话入库链接用）
#include "pdfdocstore.h"    // 讲义对齐区间（PdfAlignRange，播放器页码浮层缓存用）
#include "settingsdialog.h" // openSettings 用 SettingsDialog::Page（设置页枚举索引）
#include "subtitletypes.h"
#include "tasktypes.h"

class QAction;

class QStackedWidget;
class QPushButton;
class QLabel;
class QDialog;
class QMenu;
class QNetworkReply;
class PlotRunner;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QSizeGrip;
class QTimer;
class QToolBar;
class QToolButton;
class QVBoxLayout;
class QWidget;
class AssistantDialog;
class KnowledgeLibraryWidget;
class PaperLibraryWidget;
class ClipManagerWidget;
class CourseListView;
class KnowledgeMapWidget;
class LiveSubtitleController;
class QaAgent;
class SubtitleCoordinator;
class TextPolisher;
class PdfViewerWindow;
class LiteratureFinder;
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

    // zhiying:// 协议跳转入口（main.cpp 的协议监听回调到这；第二实例转发/首实例自启共用）
    void openJumpUrl(const QString &url);

public slots:
    void showStatusMessage(const QString &message, int timeoutMs = 5000);

protected:
    void closeEvent(QCloseEvent *event) override; // 退出前统一补杀外部进程
    void resizeEvent(QResizeEvent *event) override; // 窗口缩放时保持切换按钮贴边居中
    bool eventFilter(QObject *obj, QEvent *event) override; // 视频画面几何变化 → 切换条重定位

private:
    void setupCentralLayout();
    void buildMenus();
    void buildSideBar();
    void openCommandPalette(); // Ctrl+K：助手浮窗前置（意图引擎直连 27 手）
    void buildStatusBar();
    void wireActions();
    void wireCourseSignals();
    void wireSubtitleSignals();
    void wireClipSignals();
    void wireEnhanceSignals();
    void wireTaskSignals();
    void wireKnowledgeSignals(); // 知识文档页/知识点弹窗（原 wireCardSignals，卡片面板已并入文档）

    // 课程 / 播放 行为（打开与批量导入合一）
    void chooseOpenVideo();
    // resumeOverrideMs >= 0 时以该位置续播（zhiying:// 协议跳转用），不再读观看历史
    void openMediaPath(const QString &path, qint64 resumeOverrideMs = -1);
    void handleCourseAction(const QString &path, const QString &op);
    // 移除课程：清掉与该视频相关的一切数据（任务队列/实时识别/校对/字幕/断点/
    // 观看历史/最近列表/音频缓存/降噪副本/字幕磁盘缓存），列表项本身也一并移除
    void purgeVideoData(const QString &path);
    void addToRecentList(const QString &path);
    void rebuildRecentMenu();

    // 观看历史：节流写位置、续播跳转、课程列表“播过”标记、文件缺失提示
    void onHistorySaveTick();
    void flushHistory();
    void refreshCoursePlayedMark(const QString &path);
    void restoreHistoryCourses(); // 启动时把历史记录铺进课程列表

    // 字幕：当前片实时识别，其他片与任务队列一致整段语音生成。
    // 识别→校对→已保存的状态机在 SubtitleCoordinator（m_subCoord），本类只做 UI 同步
    void syncSubtitlesFor(const QString &path);
    // 薄转发到 m_subCoord（识别/校对/固化等逻辑的宿主在协调器）
    void persistSubtitles(const QString &path);
    // 手动「AI 优化字幕」：当前片直接跑，其他片入队；已保存字幕也可重跑
    void optimizeSubtitles(const QStringList &paths);
    // 手动「翻译字幕」（双语，2026-11-13 自子项目移植）：一律入队 Translate 任务，可反复重跑
    void translateSubtitles(const QStringList &paths);
    void startSubtitleGeneration(const QString &path, bool quiet = false);
    // 内容总结成稿：生成完成后落库、打开视频时回填（size/mtime 新鲜度与字幕成稿一致）
    void persistSummary(const QString &path, const QString &text);
    // 总结面板「编辑→保存」：修订文本落库（与生成成稿同库同权，重开直接回填修订稿）
    bool loadCachedSummary(const QString &path, QString *out);
    void applySubtitleSettings(); // 从设置读文字颜色/字号并应用到播放器
    void applyEnhanceSettings();  // 从设置读画质增强参数/模式并推给滤镜线程与 Agent
    bool m_pendingEnhanceOffsets = false; // 设置保存回调置位：本次保存携带用户微调偏移
    bool m_enhanceStageTouched[4] = { false, false, false, false }; // 保存时各段触摸标记（dlg 只在回调作用域可见）
    void syncKeySegments(const QString &path); // 断点库 → 画质 Agent 重点片段（协作接口）
    // ---- 右栏弹出/收回 ----
    int panelFittedWidth() const;    // 右栏"刚好放下标签条"的宽度（自动贴合，锁定为面板宽度）
    void positionPanelToggle();      // 切换按钮：展开时贴面板左缘，收起时贴窗口右缘（等高对齐）
    void toggleRightPanel();         // 弹出/收回右栏（只做 show/hide，面板大小恒定）
    void updatePanelToggleLook();    // 切换按钮两态样式：展开低调/收起显性
    void onSubtitleToggleRequested(bool enabled);

    // 断点
    void syncClipsFor(const QString &path);
    void rebuildClipMarkers(const QString &path);
    void addManualClip();
    void runClipKeywords(const QString &path, const QString &keywordText);
    void detectClipKeywords(const QString &keywordText);
    // 面板「AI 自动断点」→ 队列任务（云端）；guidance 为关键词框的关注点（空=自动切分）
    void enqueueAiClip(const QString &path, const QString &guidance = QString());
    bool aiClipAvailable() const;            // 已配在线 API Key → 可 AI 自动断点
    void enqueueKnowledge(const QString &path); // 右键「抽取知识点」→ 队列任务（云端）
    void enqueueCards(const QString &path);     // 右键/面板「生成知识卡片」→ 队列任务（云端）
    void exportCardsToObsidian(const QString &path); // 知识卡片增量导出到 Obsidian Vault
    // 知识文档整合导出：内容总结+知识卡片+知识地图+术语索引 → 单个 Markdown 文件
    // （文件对话框默认落在视频所在目录；DocExport 组稿，见 src/kb/docexporter.h）
    void exportMergedDocument(const QString &path);
    void handleClipJump(qint64 ms);
    void onSceneClipCandidate(qint64 ms);
    void jumpToClip(bool next);

    // 知识地图（思维导图）：弹窗展示 + 跨视频跳转（生成/补全入口在 AI 助手对话）
    void refreshKnowledgeMap();          // 导图弹窗数据跟随（当前播放视频）
    void showMapDialog();                // 「导图」：非模态大窗内嵌思维导图页
    void showKnowledgeWindow();          // 「知识」：独立知识窗口（总结/卡片/知识点/导图）
    void handleKnowledgeJump(const QString &path, qint64 ms); // 跨视频跳转（当前片 seek，否则带续播覆盖打开）

    // 知识文档（generate_doc 编排：缺失材料按需入队，产物落知识文档）
    QString enqueueKnowledgeDoc(const QString &path); // 返回空=已入队；非空=未入队原因（已同步状态栏）

    // AI 助手（独立浮动对话小窗）：用户一句话表达需求 → 意图解析（云端+离线兜底）→
    // 按指令分发到任务队列/QaAgent/播放器/知识中心。知识功能的对话式统一入口。
    void openAssistant();                              // 「助手」按钮/菜单：打开对话小窗
    // 知识库（📚 独立非模态窗）：全部知识文档的列表与阅读（双层架构的知识层入口）
    void openKnowledgeLibrary();
    void handleLibraryRegenerate(const QString &type, const QString &sourcePath); // 再生成编排
    void wireKnowledgeLibrary(KnowledgeLibraryWidget *w); // 库实例信号统一接线
    void switchWorkLayer(bool literature);                // 双层切换（栈页/切换钮/工具栏）
    // 文献 Agent（L2-L4）：当前打开文献的 深读问答 / 速读笔记 / 对照翻译
    QString requireOpenPaper();
    QString paperPagesMaterial(const QString &pdfPath, int budget) const;
    // 深读双路径材料（P0a 第 2 块）：≤100K 字符且估 token ≤ 60% 窗口 → 全上下文；
    // 否则按 question 检索词给页打分取 Top 页（无 question 时顺序取前段）。
    // usedPagesOut/fullContextOut 可空（速读/日志用）。
    QString paperDeepMaterial(const QString &pdfPath, const QString &question,
                              int *usedPagesOut = nullptr, bool *fullContextOut = nullptr,
                              int *totalPagesOut = nullptr) const;
    void finishPaperDoc(const QString &pdfPath, const QString &type, const QString &title,
                        const QString &body);
    void dispatchPaperAsk(const QString &question);
    void dispatchPaperSummarize();
    void dispatchPaperTranslate();
    // 绘图脚本生成+执行（2026-11-14 赛题"代码与绘图脚本生成"）：读当前文献页文本 →
    // 云端生成 standalone matplotlib 脚本 → 便携 Python 执行 → 图+脚本展示对话并入知识库。
    // requirement = 用户绘图需求原话（空 = AI 自主选最有价值的图表）
    void dispatchPaperPlot(const QString &requirement);
    void ensureFigureNotes(const QString &pdf, const std::function<void()> &onReady); // P1 图表页理解
    // 多篇综述（2026-11-14 P0b）：2~8 篇文献单请求跨篇对比矩阵+综述，[论文N] 引用可对照
    void dispatchPaperReview(const QStringList &pdfPaths);
    void handleAssistantUtterance(const QString &text); // 用户提交一句话 → 异步解析
    void dispatchAssistantCommand(const AgentCommand &cmd); // 解析结果 → 执行 + 回执
    // 助手链式续跑触发：字幕完毕的两路时机（队列任务完成/实时识别完成）共用，
    // 无论成败都取走链条（防迟到复活），跨视频不执行
    void runAssistChain(const QString &path, bool ok);
    void executeAssistantMaintain(const AgentCommand &cmd); // maintain：知识点/卡片增删改
    // 画面抓取进对话：frame 指令（announce=作为回答主文）与回答时间戳自动嵌帧共用
    void grabAndAttachFrames(const QString &video, const QVector<qint64> &msList, bool announce);
    void attachAnswerFrames(const QString &video, const QString &answerText); // 扫回答 [MM:SS] → 嵌帧
    // 答疑成稿收尾：回答里的 [时间] 引用**就地**内嵌对应画面帧（提炼类"一条文字+一张图"）
    void finishQaAnswerWithFrames(const QString &video, const QString &answer);
    AgentContext collectAgentContext() const;          // 现场状态快照（喂给意图引擎）
    void updateAssistantVideoHeader();                 // 顶部视频状态行（换片/数据变化时刷）
    void assistantTaskNote(const QString &path, TaskOp op, bool ok,
                           const QString &message);    // 队列任务完成/失败 → 对话窗回执
    void writeQaCard(const QString &path, const QString &question, const QString &answer,
                     qint64 startMs);                  // 答疑卡入卡（卡片面板/助手共用）
    // 文献检索/对比成稿入卡（KnowledgeCard::Qa）：进知识文档组稿、可 Obsidian 导出——
    // 文献结果持久化的正解（对话窗成稿是会话态，重启即丢）
    void writeLiteratureCard(const QString &question, const QString &answer);
    QString assistantCapabilityHtml() const;           // 能力清单（离线兜底/用法咨询）

    // ---- 讲义/论文（PDF 解析入库 + 时刻↔页码对齐 + 查看器 + 页码锚点闭环）----
    void linkHandoutPdf(const QString &videoPath);  // 「关联讲义/论文 PDF…」：选文件→关联→入队解析
    QString linkifyAnswer(const QString &plain) const; // 答疑成稿统一链接化（时间戳 + [页 N]）
    void openPdfPageAt(const QString &docList, int page); // 页码锚点点击 → 查看器定位（多份消歧）
    void refreshHandoutAlign(); // 当前视频的对齐区间缓存重建（换片/关联或对齐变化时）

    // ---- 文献检索与对比（AI 助手工具层：S2+arXiv 检索 → LLM 点评/对比 → PDF 入库）----
    void ensureLitFinder();                          // 懒建检索组件 + 信号一次性接线
    QString papersMaterialHtml() const;              // m_litResults → 回答尾部的列表卡片 HTML
    QString paperCardHtml(int idx) const;            // 单篇卡片（元数据 + 入库链接）
    void handlePaperDownload(int idx);               // 「📥 入库」：下载 PDF → 挂讲义 → 入队解析
    void dispatchFindPapers(const AgentCommand &cmd);   // 查文献分支
    void dispatchComparePapers(const AgentCommand &cmd); // 对比文献分支

    // M6 批量任务
    // 统一入队入口：所有 addTasks 调用都走这里——不自动切换标签页，
    // 并按入队结果显示状态栏反馈（已完成/已在队列时说明为何没加入）。返回实际入队条数。
    // note 为附注（如"正在播放的视频已跳过"），拼在反馈消息里。
    // waitOps：前置任务门（同视频这些操作在排队/执行中则本任务留在队列等，
    // 见 TaskManager::hasPendingOpFor）——知识链排序用（导图等知识点）。
    int enqueueTasks(const QStringList &paths, TaskOp op, const QString &arg = QString(),
                     bool quiet = false, const QString &note = QString(),
                     const QVector<TaskOp> &waitOps = QVector<TaskOp>());
    void onBatchTaskCompleted(int id, const QString &path, TaskOp op, bool ok,
                              const QString &message, const QString &resultText);

    // M7 导出 / 设置 / 帮助
    void exportVideo();
    void openSettings(SettingsDialog::Page page = SettingsDialog::PageGeneral);
    void onDenoiseSettingsChanged(); // 降噪设置变更：当前视频立即重建降噪副本并换源
    void openHelp();

    // M5 增强
    void updateStatusBadge();
    void onEnhanceAgentStateChanged(int state, const QString &summary); // 画质Agent徽章/日志
    void applySubtitlePanelSize(bool visible); // 字幕面板展开/收起时分配分割器尺寸

    QAction *registerAction(const QString &name, QAction *action);
    QAction *action(const QString &name) const;

    // 任务队列互斥：某片是否有排队中/执行中的队列任务（有则禁止入队/禁止切到它播放）
    bool hasActiveTaskFor(const QString &path) const;

    // 常驻侧栏布局：横向两列 —— 左=竖向（视频 / 字幕面板），右=面板标签区
    // （三面板：课程/断点/任务；日志不在 UI 显示）。启动默认展开。
    // 面板宽度恒=标签贴合宽（自动贴合），切换只做 show/hide，大小不因切换改变。
    // 双层工作区：m_layerStack(0=视频层页 ｜ 1=文献层页)，切换条按钮控制。
    QStackedWidget *m_layerStack = nullptr;
    // 层选择器（▶视频层/📄文献层）：并入两条工具栏行首（2026-11-14 排版定案——
    // 层与工具的从属关系一眼可见，原工具栏下方独立切换条取消）。每栏一对，状态同步。
    QVector<QPair<QToolButton *, QToolButton *>> m_layerSwitchPairs;
    PaperLibraryWidget *m_paperLibrary = nullptr;
    QWidget *m_sideBar = nullptr;       // GPT 骨架左侧栏（层切换+导航+底部工具）
    QSplitter *m_verticalSplit = nullptr;
    QTabWidget *m_rightTabs = nullptr;
    QToolButton *m_panelToggle = nullptr;    // 右栏左缘的弹出/收回按钮（浮层，贴合面板/窗口右缘）
    bool m_panelExpanded = true;             // 是否展开（启动默认展开）
    bool m_fullscreenOn = false;             // 全屏中（全屏下经菜单/快捷键切换右栏应忽略）

    VideoPlayerWidget *m_playerWidget = nullptr;
    CourseListView *m_courseList = nullptr;
    SubtitleEditorWidget *m_subtitleEditor = nullptr;
    ClipManagerWidget *m_clipMgr = nullptr; // 断点面板（原「断点管理」+右栏「断点标签」合并）
    TaskManager *m_taskMgr = nullptr;
    TaskQueuePanel *m_taskQueuePanel = nullptr;
    LiveSubtitleController *m_liveSub = nullptr;
    // 双层架构（2026-11-13）：知识容器收敛为 documents 表 + 知识库/文档视图；
    // 旧 hub（总览/知识文档/讲义页签）与卡片/知识点面板整体移除。
    QDialog *m_mapDialog = nullptr;              // 知识地图弹窗（非模态，懒创建）
    KnowledgeMapWidget *m_mapDialogView = nullptr; // 弹窗内的思维导图页实例
    // 右栏「课程」页：面板下拉与堆栈（标签/任务 切换）
    // AI 助手（独立对话小窗，懒创建）：意图引擎 + 助手专用答疑器 + 对话窗本体。
    // 答疑器独立于 m_qaAgent（卡片面板答疑各自成卡、流式互不串扰）
    AssistantDialog *m_assistant = nullptr;
    KnowledgeAgent *m_agent = nullptr;
    QaAgent *m_assistQa = nullptr;
    // PDF 查看器（懒创建的非模态独立窗；WA_DeleteOnClose，QPointer 防悬垂）
    QPointer<PdfViewerWindow> m_pdfViewer;
    // 知识库（懒创建）：独立窗口本体 + 助手右侧实例（两实例同听 DocumentStore::changed）
    QPointer<QDialog> m_libraryWindow;
    KnowledgeLibraryWidget *m_libraryWinPanel = nullptr;
    KnowledgeLibraryWidget *m_assistLibrary = nullptr;
    // 当前视频的讲义对齐区间缓存（positionMsChanged 逐 tick 查内存不查库）
    QVector<PdfAlignRange> m_activeAlign;
    // 文献检索（懒创建）：最近一次检索结果集（对话「📥 入库」链接按下标取）+ 流式代次
    LiteratureFinder *m_litFinder = nullptr;
    QVector<PaperInfo> m_litResults;
    QVector<PaperInfo> m_comparePapers;              // 对比两步收集（A → B → 组材料）
    QString m_litQuery;                              // 当前检索主题（searchFinished 回调组装材料）
    QString m_litCompareB;                           // 对比 B 篇名称（A 就绪后补发查找）
    int m_litChatGen = 0;                            // 文献检索/对比/流式的总代次（任一新动作作废旧流）
    QNetworkReply *m_litChatReply = nullptr;         // 在途流式请求（停止/新检索作废）
    PlotRunner *m_plotRunner = nullptr;              // 在跑绘图脚本执行器（新派发 stop 旧的）
    qint64 m_assistAskedMs = 0;         // 助手答疑的播放位置（答疑卡时间戳）
    // 字幕缺失链式识别：动作需要字幕但该视频还没有 → 先入队「识别字幕」，
    // 记住原指令；识别任务完成后自动续跑（path → 原指令整包，guidance 等参数不丢；
    // 识别失败/入队被拒即取走，防"迟到复活"或悬空等待）
    QHash<QString, AgentCommand> m_assistChain;
    QString m_assistLastUtterance;      // 助手最近收到的原话（chat/答疑兜底用）
    QNetworkReply *m_assistChatReply = nullptr; // 助手闲聊/用法咨询的在途流式请求
    int m_assistChatGen = 0;            // 该请求的代次（新一轮提问即作废旧流）
    std::atomic<int> m_assistFrameGen{0}; // 对话嵌帧抓取代次（换视频/新提问/退出作废在途抓帧；线程池跨线程读）
    SubtitleCoordinator *m_subCoord = nullptr; // 字幕状态机（识别→校对→已保存）
    // 画质 Agent（徽章展示用；详情来自播放器 enhanceAgentStateChanged 信号）
    int m_enhanceAgentState = 0;    // 0 评估中 / 1 已锁定（与 EnhanceAgent::State 对应）
    QString m_enhanceAgentSummary;  // 最近一次流转摘要（原因+参数+ffmpeg 链）
    bool m_enhanceAgentMode = false; // 是否智能 Agent 模式（决定徽章文案）
    QMenu *m_recentMenu = nullptr;
    QStringList m_recentPaths;

    // 观看历史 / 续播状态
    QTimer *m_historySaveTimer = nullptr; // 播放位置节流写入（1s）
    qint64 m_pendingResumePos = 0;        // 本次打开的续播目标（实时识别锚点用）

    QMap<QString, QAction *> m_actions;
};

#endif // MAINWINDOW_H
