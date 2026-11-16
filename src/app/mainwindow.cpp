#include "mainwindow.h"

#include "mediautils.h"

#include "assistantdialog.h"
#include "plotrunner.h" // 绘图脚本执行（便携 Python，2026-11-14 赛题通道）
#include "deepreadcore.h" // 深读引擎纯函数层（路由/估 token/证据核验，与自测共享）
#include "cardstore.h"
#include "docexporter.h"
#include "knowledgemapwidget.h"
#include "mindmap.h"
#include "docassetstore.h"
#include "mindmapstore.h"
#include "clipdetector.h"
#include "clipstore.h"
#include "clipwidgets.h"
#include "courselistview.h"
#include "framegrabber.h"
#include "livesubtitlecontroller.h"
#include "logger.h"
#include "obsidianexporter.h"
#include "paperlibrarywidget.h"
#include "pdfdocstore.h"
#include "pdfviewerwindow.h"
#include "processregistry.h"
#include "protocollink.h"
#include "qaagent.h"
#include "asrhelpers.h"
#include "subtitlecache.h"
#include "subtitleeditorwidget.h"
#include "subtitlestore.h"
#include "subtitletranslator.h" // 翻译字幕（双语）：available() 判定 + 入口守卫
#include "taskmanager.h"
#include "taskpanels.h"
#include "exportdialog.h"
#include "helpdialog.h"
#include "historystore.h"
#include "knowledgestore.h"
#include "documentstore.h"
#include "knowledgelibrarywidget.h"
#include "llmutils.h"
#include "settingsdialog.h"
#include "subtitlecoordinator.h"
#include "summarygenerator.h"
#include "textpolisher.h"
#include "theme.h"
#include "videoenhancer.h"
#include "videoPlayerWidget.h"
#include "asrengine.h"

#include <QCloseEvent>
#include <QResizeEvent>
#include <QDialog>
#include <QScreen>
#include <QDir>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QAction>
#include <QActionGroup>
#include <QDateTime>
#include <QSettings>
#include <QApplication>
#include <QColor>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QNetworkReply>
#include <QSizeGrip>
#include <QWindow>
#include <QPair>
#include <QRegularExpression>
#include <QtConcurrent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QStatusBar>
#include <QSplitter>
#include <QPointer>
#include <QTabBar>
#include <QTabWidget>
#include <QTreeWidget>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QJsonArray>
#include <QJsonDocument>
#ifdef HAVE_QTPDF
#include <QPdfDocument>
#include <QPdfPageNavigator>
#endif
#include <QUrl>
#include <QVBoxLayout>

namespace {

// 答疑文本 → HTML：转义 + [时:分:秒] 链接化（与 AssistantDialog::linkifyTimestamps 同
// 口径），且带画面的引用在其下方**就地**内嵌可点缩略图——提炼类回答呈现为
// "一条文字 + 一张对应画面"。frames = 引用时刻ms → 缩略图路径。
// 讲义页码锚点 [页 N] 与时间戳正则互不重叠，随后统一交 LlmUtils::linkifyPageRefs。
QString qaAnswerHtmlWithFrames(const QString &answer, const QHash<qint64, QString> &frames,
                               const QStringList &handoutDocs)
{
    const QString escaped = answer.toHtmlEscaped();
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it =
        AssistantDialog::timestampRegex().globalMatch(escaped);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        out += escaped.mid(last, m.capturedStart() - last);
        const qint64 ms = AssistantDialog::timestampMs(m.captured(1));
        out += QStringLiteral("<a href=\"#t=%1\" style=\"color:#4A90D9;\">%2</a>")
                   .arg(QString::number(ms / 1000), m.captured(0));
        const auto f = frames.constFind(ms);
        if (f != frames.constEnd()) {
            out += QStringLiteral(
                       "<br><a href=\"#t=%1\"><img src=\"%2\" width=\"240\" "
                       "style=\"border:1px solid #444444;border-radius:4px;\"></a>")
                       .arg(QString::number(ms / 1000), QUrl::fromLocalFile(*f).toString());
        }
        last = m.capturedEnd();
    }
    out += escaped.mid(last);
    out = LlmUtils::linkifyPageRefs(out, handoutDocs);
    return out.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
}

// ---- 深读引擎双路径（P0a 第 2 块，2026-11-14）----
// 路由/估 token/证据核验的纯函数在 src/agent/deepreadcore.h（与自测共享实现）；
// 页打分与材料拼装（涉及 PdfDocStore）留在本文件。

} // namespace

// 内容总结成稿：生成完成后落库、打开视频时回填（size/mtime 新鲜度与字幕成稿一致）
void MainWindow::persistSummary(const QString &path, const QString &text)
{
    if (path.isEmpty() || text.isEmpty())
        return;
    const QFileInfo fi(path);
    HistoryStore::instance().setSummaryText(path, text, fi.size(),
                                            fi.lastModified().toMSecsSinceEpoch());
    // 双层架构：总结成稿同步 upsert 为知识文档（知识库可见；再生成=重跑总结任务）
    DocumentStore::instance().refreshDerivedDocumentsFor(path);
}

bool MainWindow::loadCachedSummary(const QString &path, QString *out)
{
    if (path.isEmpty())
        return false;
    QString text;
    qint64 size = 0, mtime = 0;
    if (!HistoryStore::instance().summaryTextFor(path, &text, &size, &mtime))
        return false;
    // 视频文件被改动/重新导出 → 旧总结作废，删除记录以免下次再命中
    const QFileInfo fi(path);
    if (!fi.exists() || fi.size() != size || fi.lastModified().toMSecsSinceEpoch() != mtime) {
        HistoryStore::instance().removeSummary(path);
        return false;
    }
    if (text.isEmpty())
        return false;
    if (out)
        *out = text;
    return true;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("知映 Knowledge Mapping"));
    resize(1280, 820);
    setMinimumSize(1024, 700);

    qApp->setStyleSheet(Theme::appStylesheet());

    setupCentralLayout();
    buildMenus();
    buildToolBar();
    buildStatusBar();
    wireActions();
    wireCourseSignals();
    wireSubtitleSignals();
    wireClipSignals();
    wireEnhanceSignals();
    wireTaskSignals();
    wireKnowledgeSignals();
    rebuildRecentMenu();

    // 知识文档迁移：旧容器（总结/卡片/知识点/导图/关键画面/自测题）一次性收敛为
    // documents 行（门控幂等；旧表保留为内部中间产物）。GUI 起来前跑，量小毫秒级
    DocumentStore::instance().migrateLegacyIfNeeded();

    // 观看历史：播放位置节流落盘（1s），退出前再 flush 一次
    m_historySaveTimer = new QTimer(this);
    m_historySaveTimer->setInterval(1000);
    connect(m_historySaveTimer, &QTimer::timeout, this, &MainWindow::onHistorySaveTick);
    m_historySaveTimer->start();

    // 打开即恢复历史：把曾经播放过的视频直接铺进课程列表（缺失文件会列在列表里，双击时提示清除）
    restoreHistoryCourses();
    refreshKnowledgeMap(); // 历史恢复后知识地图可立即聚合出数据

    Logger::instance().info(QStringLiteral("程序已启动 — 知映 Knowledge Mapping"));
}

MainWindow::~MainWindow() = default;

// 窗口缩放时保持切换按钮贴边且垂直居中
void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    positionPanelToggle();
}

// 用户在识别/导出进行中关窗时，QProcess 的子进程不会随父进程退出，
// 这里统一补杀注册过的 ffmpeg/llama-cli 等外部进程，避免孤儿进程占用 CPU
void MainWindow::closeEvent(QCloseEvent *event)
{
    // 助手窗已无 parent（任务栏独立显示）：主窗口关闭时必须显式一并关闭，
    // 否则它作为最后一个窗口会让进程继续存活（quitOnLastWindowClosed 不触发）
    if (m_assistant)
        m_assistant->close();
    // 作废在途的对话嵌帧抓帧（池线程捕获 this；不加此行，退出后线程仍会读成员并
    // invokeMethod 打在半析构对象上——上一轮只中止了三条网络链路，漏了这条线程链路）
    ++m_assistFrameGen;
    // 中止助手的在途请求：闲聊流式/意图解析/答疑的回调都捕获了 this，
    // 退出后若网络响应才到，会打在半析构的主窗口上（退出期崩溃）
    if (m_assistChatReply) {
        LlmUtils::cancelReply(m_assistChatReply);
        m_assistChatReply = nullptr;
    }
    if (m_litChatReply) { // 文献点评/对比的在途流式一并中止
        LlmUtils::cancelReply(m_litChatReply);
        m_litChatReply = nullptr;
    }
    if (m_agent)
        m_agent->cancel();
    if (m_assistQa)
        m_assistQa->stop();
    if (m_litFinder)
        m_litFinder->stop(); // 在途检索/下载中止（QSaveFile 半截自动放弃）
    // 先停节流 timer，避免销毁期间再触发访问半析构的播放器
    if (m_historySaveTimer)
        m_historySaveTimer->stop();
    // 必须先落盘再 stop：QMediaPlayer::stop() 会把位置重置为 0
    flushHistory();
    // 实时识别进行中：把已识别的部分进度也落盘（下次打开从断点续识别）
    if (m_subCoord)
        m_subCoord->persistActiveProgress(m_playerWidget->currentFilePath());
    // 提前停播放并带超时等后端安静，规避“seek 进行中销毁播放器”的退出死锁
    if (m_playerWidget)
        m_playerWidget->shutdownPlayback();
    // 归还数据库连接给 Qt，避免退出清理阶段挂起
    HistoryStore::instance().shutdown();
    // 停掉校对中/待校对的排队块（本地 llama 通道已移除，此处只作废在途在线请求）
    if (m_subCoord)
        m_subCoord->shutdownPolish();
    // 任务队列收尾：中止内容总结中/排队的请求，标记剩余任务取消
    if (m_taskMgr)
        m_taskMgr->stopAll();
    ProcessRegistry::killAll();
    QMainWindow::closeEvent(event);
}

void MainWindow::showStatusMessage(const QString &message, int timeoutMs)
{
    statusBar()->showMessage(message, timeoutMs);
}

void MainWindow::setupCentralLayout()
{
    auto *central = new QWidget(this);
    // 双层工作区（2026-11-13 用户定案）：外层=层切换条 + 层栈；
    // 视频层页内部 = 原「水平：视频列 + 右栏」结构原样下沉（几何配合零改动）。
    auto *outerLay = new QVBoxLayout(central);
    outerLay->setContentsMargins(0, 0, 0, 0);
    outerLay->setSpacing(0);

    // 层选择器已并入工具栏行首（buildToolBar，2026-11-14 排版定案）——此处不再有独立切换条
    m_layerStack = new QStackedWidget(central);
    outerLay->addWidget(m_layerStack, 1);

    auto *videoLayerPage = new QWidget(m_layerStack);
    auto *rootLayout = new QHBoxLayout(videoLayerPage); // 水平：视频列(拉伸) + 右栏(固定贴合宽)
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // 批量任务管理器：跨面板共享同一队列（GUI 线程调度，重活走后台线程）
    m_taskMgr = new TaskManager(this);
    // 课程存在性回调：副本类产物（降噪/AI画质）完成落盘前校验，课程已被移除
    // 就丢弃产物不写回（防迟到的完成事件把已删课程的副本重新写到磁盘）
    m_taskMgr->setCourseContains([this](const QString &p) { return m_courseList->hasPath(p); });

    // 实时字幕控制器：B 站式"边看边出"——锚定播放头滚动识别，跳转即重锚
    m_liveSub = new LiveSubtitleController(this);
    m_liveSub->setPositionProvider(
        [this]() { return m_playerWidget ? m_playerWidget->positionMs() : qint64(0); });

    // 字幕协调器：识别→校对→已保存 状态机（从本类拆出的独立控制器，不持有控件）
    SubtitleCoordinator::Context ctx;
    ctx.currentVideoPath = [this]() { return m_playerWidget->currentFilePath(); };
    ctx.playheadMs = [this]() { return m_playerWidget->positionMs(); };
    ctx.mediaDurationMs = [this]() { return m_playerWidget->durationMs(); };
    ctx.subtitlesEnabled = [this]() { return m_playerWidget->subtitleEnabled(); };
    ctx.courseContains = [this](const QString &p) { return m_courseList->hasPath(p); };
    ctx.confirmModelSwitch = [this](const QString &oldModel, const QString &curModel) {
        const auto ans = QMessageBox::question(
            this, QStringLiteral("更改字幕模型"),
            QStringLiteral("该视频现有字幕由「%1」生成，当前模型为「%2」。\n"
                           "重新生成将以「%2」覆盖现有字幕，确定继续吗？")
                .arg(oldModel, curModel),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        return ans == QMessageBox::Yes;
    };
    ctx.onModelWipe = [this](const QString &p) {
        m_playerWidget->clearSubtitles();
        if (p == m_subtitleEditor->videoPath())
            m_subtitleEditor->reload();
    };
    ctx.enqueue = [this](const QStringList &paths, TaskOp op, const QString &arg, bool quiet) {
        return enqueueTasks(paths, op, arg, quiet, QFileInfo(paths.value(0)).fileName());
    };
    m_subCoord = new SubtitleCoordinator(std::move(ctx), m_taskMgr, m_liveSub, this);
    connect(m_subCoord, &SubtitleCoordinator::notifyUser, this,
            [this](const QString &msg, int timeoutMs) { statusBar()->showMessage(msg, timeoutMs); });
    // 校对每块写回存储 → 当前画面与字幕面板立即用新文本刷新（不重载视频、不打断编辑）
    connect(m_subCoord, &SubtitleCoordinator::subtitlesChanged, this,
            [this](const QString &path) {
                if (path == m_playerWidget->currentFilePath())
                    m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
                if (path == m_subtitleEditor->videoPath())
                    m_subtitleEditor->refreshFromStore();
            });

    // 主区域：视频列（左，占满剩余宽度）+ 右侧面板标签区（右，固定自适应宽度）。
    // 右栏宽度恒等于标签贴合宽（panelFittedWidth 自动贴合内容），切换只做显示/隐藏——
    // 面板大小不因切换/窗口变化而改变，切换过程不出现黑条（旧分割器+宽度动画的顽疾）。
    // 右栏标签顺序：课程/断点/任务；知识中心独立成窗（工具栏「知识」弹出）；启动默认展开。
    m_verticalSplit = new QSplitter(Qt::Vertical, central);
    m_verticalSplit->setChildrenCollapsible(false);
    rootLayout->addWidget(m_verticalSplit, 1);

    // 视频：真实播放引擎（Qt Multimedia）
    m_playerWidget = new VideoPlayerWidget(m_verticalSplit);
    m_playerWidget->setObjectName(QStringLiteral("videoSurface"));
    m_playerWidget->setMinimumWidth(320);

    // 字幕面板：字幕编辑器（播放器控制栏「字幕面板」按钮控制显隐，默认收起）。
    // 收起只是不显示——实时识别的 refreshFromStore / setVideo 照常写入，打开即见最新内容。
    m_subtitleEditor = new SubtitleEditorWidget(m_verticalSplit);
    m_subtitleEditor->setMinimumHeight(120);
    m_subtitleEditor->hide();

    m_verticalSplit->addWidget(m_playerWidget);
    m_verticalSplit->addWidget(m_subtitleEditor);
    m_verticalSplit->setStretchFactor(0, 1);
    m_verticalSplit->setStretchFactor(1, 0);

    // 右列：面板标签区。标签用两字短名，全名进 tooltip；日志不在 UI 显示。
    // objectName 供 QSS 紧凑化作用域（#rightPanel）使用。
    // （2026-09-26 底部垫条/宽度锁实验撤销：面板恢复可拖宽，垫条对齐去掉——
    //  用户权衡后选择"可拖宽看长文"，接受面板底部与控制栏错位一条。）
    m_rightTabs = new QTabWidget(central);
    m_rightTabs->setObjectName(QStringLiteral("rightPanel"));

    // ---- 三页签（原形式）：课程 | 标签 | 任务 ----
    QWidget *coursePage = new QWidget(m_rightTabs);
    auto *courseLay = new QVBoxLayout(coursePage);
    courseLay->setContentsMargins(4, 4, 4, 4);
    m_courseList = new CourseListView(coursePage);
    courseLay->addWidget(m_courseList);
    m_rightTabs->addTab(coursePage, QStringLiteral("课程"));

    m_clipMgr = new ClipManagerWidget(m_rightTabs);
    m_rightTabs->addTab(m_clipMgr, QStringLiteral("标签"));
    m_taskQueuePanel = new TaskQueuePanel(m_taskMgr, m_rightTabs);
    m_rightTabs->addTab(m_taskQueuePanel, QStringLiteral("任务"));

    // 知识区（双层架构 2026-11-13）：旧 hub（总览/知识文档/讲义页签）与卡片/知识点
    // 面板整体移除——知识产物收敛为 documents 表，经知识库窗口与助手右侧实例展示。

    // ---- 右栏弹出/收回切换按钮：浮层细条，展开时紧贴面板左缘，收起时贴窗口右缘；
    // 与视频可视区等高（底边截止在进度条顶线）。展开态低调半透明，收起态显性化。
    // 单击/工具菜单/Ctrl+R 均可切换。面板宽度恒=标签贴合宽（自动贴合），
    // 切换只做 show/hide——无动画、无中间态，黑条/内框漂移无从产生。
    m_panelToggle = new QToolButton(central);
    m_panelToggle->setToolTip(QStringLiteral("展开/收起右侧面板（Ctrl+R）"));
    m_panelToggle->setFixedWidth(20);
    m_panelToggle->setText(m_panelExpanded ? QStringLiteral("»") : QStringLiteral("«"));
    m_panelToggle->setToolButtonStyle(Qt::ToolButtonTextOnly); // 默认 IconOnly 会导致纯文字不显示
    updatePanelToggleLook();
    connect(m_panelToggle, &QToolButton::clicked, this, &MainWindow::toggleRightPanel);
    // 视频画面区域几何变化 → 切换条重定位（消除布局晚 settle 的过期定位）
    m_playerWidget->videoSurfaceWidget()->installEventFilter(this);

    // 右栏加入水平布局（固定宽度，启动块里 setFixedWidth 锁定贴合宽）；视频列占满剩余
    rootLayout->addWidget(m_rightTabs, 0);
    rootLayout->setStretchFactor(m_verticalSplit, 1);

    // 标签条不出现“‹ ›”翻页箭头：空间不足时让标签均分铺满而非折叠成滚动钮
    m_rightTabs->tabBar()->setUsesScrollButtons(false);
    m_rightTabs->tabBar()->setExpanding(true);

    // 统一各页内边距：各面板自写的 layout margins 混用 4/6/8px，切换标签时
    // "内框到竖条的距离"会变化（用户反馈；内距取 4px 与断点页一致）。从外部统一强设（页 widget 与
    // 其 layout 双设，无论 Qt 取哪个口径都一致）。知识中心已搬独立窗口，不在此列。
    const QMargins kPageMargins(4, 4, 4, 4);
    for (QWidget *page : std::initializer_list<QWidget *>{ m_clipMgr, m_taskQueuePanel }) {
        page->setContentsMargins(kPageMargins);
        if (page->layout())
            page->layout()->setContentsMargins(kPageMargins);
    }

    // ---- 层栈装配：层0=视频层（原中央结构整页下沉）｜层1=文献层 ----
    m_layerStack->addWidget(videoLayerPage);
    m_paperLibrary = new PaperLibraryWidget(m_layerStack);
    m_layerStack->addWidget(m_paperLibrary);
    connect(m_paperLibrary, &PaperLibraryWidget::seekRequested, this,
            [this](qint64 ms) { m_playerWidget->seekToMs(ms); });
    connect(m_paperLibrary, &PaperLibraryWidget::addPapersRequested, this, [this] {
        // 全局添加：文件对话框 → 全局解析入队（path=arg=PDF，无视频绑定）
        const QStringList files = QFileDialog::getOpenFileNames(
            this, QStringLiteral("导入文献 PDF"), QString(),
            QStringLiteral("PDF 文件 (*.pdf);;所有文件 (*)"));
        if (files.isEmpty())
            return;
        int added = 0;
        for (const QString &pdf : files)
            added += enqueueTasks({ pdf }, TaskOp::ParsePdf, pdf, false,
                                  QFileInfo(pdf).fileName());
        showStatusMessage(added > 0 ? QStringLiteral("已导入 %1 份文献并加入解析队列").arg(added)
                                    : QStringLiteral("文献已在解析队列中或已解析"),
                          6000);
    });
    connect(m_paperLibrary, &PaperLibraryWidget::webSearchRequested, this,
            [this] { openAssistant(); });
    connect(m_paperLibrary, &PaperLibraryWidget::reviewRequested, this,
            [this](const QStringList &paths) { dispatchPaperReview(paths); });
    // 整篇翻译（P1）：右键直入队列（逐页翻译+术语表跨页一致）
    connect(m_paperLibrary, &PaperLibraryWidget::translateWholeRequested, this,
            [this](const QString &pdf) {
                enqueueTasks({ pdf }, TaskOp::PaperTranslateWhole, pdf);
                showStatusMessage(QStringLiteral("已加入「整篇翻译」任务（进度见任务队列）"), 5000);
            });
    connect(m_paperLibrary, &PaperLibraryWidget::removePaperRequested, this,
            [this](const QString &pdf) {
                if (QMessageBox::question(
                        this, QStringLiteral("移除文献"),
                        QStringLiteral("从文献库移除「%1」并删除其解析数据？\n（文献文件本身不会被删除）")
                            .arg(QFileInfo(pdf).fileName()),
                        QMessageBox::Yes | QMessageBox::No,
                        QMessageBox::No) != QMessageBox::Yes)
                    return;
                PdfDocStore::instance().removePdf(pdf);
                // 路径级附属数据一并清（批注/阅读状态/术语表/图表缓存——审计防残留）
                for (const HistoryStore::PaperAnnotation &a :
                     HistoryStore::instance().annotationsFor(pdf))
                    HistoryStore::instance().removePaperAnnotation(a.id);
                HistoryStore::instance().removeReading(pdf);
                HistoryStore::instance().setPaperFigures(pdf, QStringLiteral("[]"));
                HistoryStore::instance().setPaperGlossary(pdf, QStringLiteral("{}"));
                Logger::instance().info(QStringLiteral("文献已从库中移除：%1").arg(pdf));
            });
    switchWorkLayer(false);

    setCentralWidget(central);

    // 窗口显示后：按标签贴合宽锁定面板宽度（自动贴合，随 QSS/字体度量一次性计算）；
    // 0ms/300ms 两次设置等 QSS polish 落定。宽度此后恒定，切换不改变。
    QTimer::singleShot(0, this, [this]() {
        const auto applyRightWidth = [this]() {
            m_rightTabs->setFixedWidth(panelFittedWidth());
            positionPanelToggle();
        };
        applyRightWidth();
        QTimer::singleShot(0, this, [this]() { positionPanelToggle(); });
        QTimer::singleShot(300, this, [this, applyRightWidth]() {
            applyRightWidth();
            QTimer::singleShot(0, this, [this]() { positionPanelToggle(); });
        });
    });
}

// 右栏"刚好放下标签条"的宽度（精确贴合，不留尾部空白）。
// 不能用 tabBar 的 tabRect/sizeHint 现值——expanding(true) 会把标签拉伸到当前面板宽，
// 自引用越算越宽。按 #rightPanel 的 QSS 单标签宽度直接累加：文本 + 水平 padding 22×2 +
// 边框 1×2 + margin-right 1 = 文本 + 47（紧凑化后的实际值；padding 与此公式必须同步改，
// 否则每标签虚高/虚窄 10px×标签数）。
int MainWindow::panelFittedWidth() const
{
    if (!m_rightTabs)
        return 0;
    const QTabBar *tb = m_rightTabs->tabBar();
    const QFontMetrics fm(tb->font());
    int sum = 0;
    for (int i = 0; i < tb->count(); ++i)
        sum += fm.horizontalAdvance(tb->tabText(i)) + 47;
    const QMargins cm = m_rightTabs->contentsMargins();
    return sum + tb->x() + cm.left() + cm.right();
}

// 右栏弹出/收回：只做 show/hide。面板宽度恒=标签贴合宽（自动贴合），
// 切换不改变面板大小，无动画、无中间态——黑条/内框漂移无从产生。
void MainWindow::toggleRightPanel()
{
    if (!m_rightTabs)
        return;
    if (m_fullscreenOn) {
        // 全屏下右栏不可见（画面挂在全屏舞台），菜单/快捷键触发的切换忽略并回弹勾选
        if (auto *a = action(QStringLiteral("tool.panel")))
            a->setChecked(m_panelExpanded);
        return;
    }
    m_panelExpanded = !m_rightTabs->isVisible();
    m_rightTabs->setVisible(m_panelExpanded);
    m_panelToggle->setText(m_panelExpanded ? QStringLiteral("»") : QStringLiteral("«"));
    updatePanelToggleLook();
    if (auto *a = action(QStringLiteral("tool.panel")))
        a->setChecked(m_panelExpanded); // 与菜单/快捷键入口同步（幂等，不触发递归）
    positionPanelToggle(); // 重定位切换条（面板左缘 ↔ 窗口右缘）
}

// 切换按钮位置与尺寸：展开时紧贴面板左缘，收起时贴窗口右缘；与视频可视区
//（不含控制栏）等高——底边停在进度条顶线，与面板底边同一水平线。
void MainWindow::positionPanelToggle()
{
    if (!m_panelToggle || !centralWidget() || !m_playerWidget)
        return;
    QWidget *surf = m_playerWidget->videoSurfaceWidget();
    if (!surf)
        return;
    QWidget *c = centralWidget();
    const int x = c->width() - m_panelToggle->width()
                  - (m_rightTabs->isVisible() ? m_rightTabs->width() : 0);
    // 视频画面区域映射到 central 坐标（按钮的父对象也是 central）
    const QPoint tl = surf->mapTo(c, QPoint(0, 0));
    // 钳制在 central 内：布局未 settled 时 mapTo 可能给过期几何，放任会盖到底部
    // 标签区/状态栏（多次弹出收回后出现的"按钮钻进状态栏"）
    int y = tl.y();
    int h = surf->height();
    if (y + h > c->height())
        h = c->height() - y;
    // 底边截止在进度条顶线（扣除浮层控制栏高度）——与视频可视区底边一致
    const int lowerH = m_playerWidget->lowerBarHeight();
    h = qMax(24, h - lowerH);
    if (y < 0)
        y = 0;
    m_panelToggle->setGeometry(x, y, m_panelToggle->width(), h);
    m_panelToggle->raise();
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
    // 视频画面区域几何一变（分割器/字幕面板/换源/全屏往返）即重新定位右栏切换条，
    // 消除"布局晚 settle 导致按钮停在过期位置"的整类问题
    if (obj == m_playerWidget->videoSurfaceWidget()
        && (event->type() == QEvent::Resize || event->type() == QEvent::Move)) {
        positionPanelToggle();
    }
    return QMainWindow::eventFilter(obj, event);
}

// 切换按钮两态样式。展开态：浅色半透明几乎隐形（融入画面边缘，用户定稿的低调样式），
// 悬停才显形；收起态：右栏已隐藏，细条是唯一常驻入口，必须一眼可见——
// 提高背景/文字对比度并加 1px 边框。
void MainWindow::updatePanelToggleLook()
{
    if (!m_panelToggle)
        return;
    if (m_panelExpanded) {
        // 展开态样式（与视频等高的整条竖带，肉眼可见但不喧宾夺主）：
        // 淡色底 + 左缘细线，悬停加亮
        m_panelToggle->setStyleSheet(QStringLiteral(
            "QToolButton{background:rgba(255,255,255,0.16);color:rgba(255,255,255,0.55);"
            "border:none;border-left:1px solid rgba(255,255,255,0.30);border-radius:0px;"
            "font-size:18px;font-weight:bold;padding:0px;}"
            "QToolButton:hover{background:rgba(255,255,255,0.40);color:rgba(255,255,255,0.95);}"
            "QToolButton:pressed{background:rgba(255,255,255,0.55);}"));
    } else {
        m_panelToggle->setStyleSheet(QStringLiteral(
            "QToolButton{background:rgba(255,255,255,0.30);color:rgba(255,255,255,0.95);"
            "border:1px solid rgba(255,255,255,0.55);border-radius:0px;"
            "font-size:18px;font-weight:bold;padding:0px;}"
            "QToolButton:hover{background:rgba(255,255,255,0.50);}"
            "QToolButton:pressed{background:rgba(255,255,255,0.65);}"));
    }
}

// 字幕面板展开/收起的尺寸分配：从视频区划出 ~220px 给编辑器（视频保持 ≥300）。
void MainWindow::applySubtitlePanelSize(bool visible)
{
    if (!m_verticalSplit)
        return;
    if (!visible) {
        m_subtitleEditor->hide();
    } else {
        m_subtitleEditor->show();
        QList<int> sizes = m_verticalSplit->sizes();
        if (sizes.size() >= 2) {
            const int h = m_verticalSplit->height();
            int video = qMax(300, sizes.at(0) - 220);
            m_verticalSplit->setSizes({video, qBound(150, 220, qMax(150, h - 300))});
        }
    }
    positionPanelToggle(); // 同步一次（可能读到旧几何，下面布局处理完再校正）
    // hide/show 触发的分割器重排是异步的：布局处理完后再定位按钮，
    // 否则读到旧的视频区高度（bug：收起字幕面板后按钮保持缩小状态）
    QTimer::singleShot(0, this, [this]() { positionPanelToggle(); });
}

QAction *MainWindow::registerAction(const QString &name, QAction *action)
{
    m_actions.insert(name, action);
    return action;
}

QAction *MainWindow::action(const QString &name) const
{
    return m_actions.value(name, nullptr);
}

void MainWindow::buildMenus()
{
    // ---- 文件 ----
    auto *fileMenu = menuBar()->addMenu(QStringLiteral("文件(&F)"));
    // 打开与批量导入合一：单选=直接播放，多选=批量导入
    registerAction(QStringLiteral("file.open"),
                   fileMenu->addAction(QStringLiteral("打开/导入视频"),
                                       QKeySequence(QStringLiteral("Ctrl+O"))));
    m_recentMenu = fileMenu->addMenu(QStringLiteral("最近播放"));
    auto *recentAct = m_recentMenu->menuAction();
    recentAct->setObjectName(QStringLiteral("actionRecent"));
    registerAction(QStringLiteral("file.recent"), recentAct);
    registerAction(QStringLiteral("file.export"),
                   fileMenu->addAction(QStringLiteral("导出视频"),
                                       QKeySequence(QStringLiteral("Ctrl+E"))));
    fileMenu->addSeparator();
    registerAction(QStringLiteral("file.exit"),
                   fileMenu->addAction(QStringLiteral("退出"), QKeySequence(QStringLiteral("Ctrl+Q")), this,
                                       &QWidget::close));

    // ---- 播放 ----
    auto *playMenu = menuBar()->addMenu(QStringLiteral("播放(&P)"));
    registerAction(QStringLiteral("play.toggle"),
                   playMenu->addAction(QStringLiteral("播放/暂停"), QKeySequence(Qt::Key_Space)));
    playMenu->addSeparator();
    // 真实跳转由 wireClipSignals 统一接线（此处挂桩 lambda 会与真实槽双触发、刷假日志）
    registerAction(QStringLiteral("play.prevClip"),
                   playMenu->addAction(QStringLiteral("上一标签"), QKeySequence(QStringLiteral("Ctrl+Left"))));
    registerAction(QStringLiteral("play.nextClip"),
                   playMenu->addAction(QStringLiteral("下一标签"), QKeySequence(QStringLiteral("Ctrl+Right"))));
    // B = 在当前时刻加手动断点（全屏下由播放器键盘事件经 addMarkerRequested 信号转入同一槽）
    registerAction(QStringLiteral("play.addClip"),
                   playMenu->addAction(QStringLiteral("在此处添加标签"), QKeySequence(Qt::Key_B)));
    playMenu->addSeparator();
    auto *speedMenu = playMenu->addMenu(QStringLiteral("倍速"));
    auto *speedGroup = new QActionGroup(this);
    speedGroup->setExclusive(true);
    const QStringList speeds = {QStringLiteral("0.5x"), QStringLiteral("0.75x"), QStringLiteral("1.0x"),
                                QStringLiteral("1.25x"), QStringLiteral("1.5x"), QStringLiteral("1.75x"),
                                QStringLiteral("2.0x")};
    for (const QString &speed : speeds) {
        auto *a = speedGroup->addAction(speed);
        a->setCheckable(true);
        a->setObjectName(QStringLiteral("actionSpeed_") + speed.chopped(1));
        if (speed == QStringLiteral("1.0x"))
            a->setChecked(true);
        speedMenu->addAction(a);
        connect(a, &QAction::triggered, this, [this, a]() {
            m_playerWidget->setRate(a->data().isValid() ? a->data().toDouble() : 1.0);
        });
        a->setData(speed.chopped(1).toDouble());
    }

    // ---- 工具 ----
    auto *toolMenu = menuBar()->addMenu(QStringLiteral("工具(&T)"));
    // 注：真实逻辑由 wireXxxSignals 统一接线，这里只建动作，避免与工具栏/右键重复并出现假日志
    registerAction(QStringLiteral("tool.subtitle"), toolMenu->addAction(QStringLiteral("生成字幕")));
    // 字幕校对改为手动入口：识别完成后不再自动跑本地 1.5B 模型
    registerAction(QStringLiteral("tool.polish"),
                   toolMenu->addAction(QStringLiteral("AI 优化字幕（重新校对当前视频）")));
    // 翻译字幕（双语，2026-11-13 自子项目移植）：入队 Translate 任务，译文回填字幕存储
    registerAction(QStringLiteral("tool.translate"),
                   toolMenu->addAction(QStringLiteral("翻译字幕（双语）")));
    registerAction(QStringLiteral("tool.detect"), toolMenu->addAction(QStringLiteral("检测标签")));
    // 注：原「知识中心」菜单项已删——知识五视图并入「AI 助手」窗口（2026-10-07 用户定案取代）
    registerAction(QStringLiteral("tool.assistant"),
                   toolMenu->addAction(QStringLiteral("知识助手")));
    registerAction(QStringLiteral("tool.library"),
                   toolMenu->addAction(QStringLiteral("知识库")));
    // 右栏显示/隐藏：与右缘细条同一条管线（toggleRightPanel）；勾选态由其双向同步。
    // 收起后细条是唯一常驻入口——历史多次"找不到按钮"，菜单+快捷键是兜底入口
    auto *panelAct = toolMenu->addAction(QStringLiteral("显示/隐藏右侧栏"));
    panelAct->setCheckable(true);
    panelAct->setChecked(m_panelExpanded);
    panelAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+R")));
    registerAction(QStringLiteral("tool.panel"), panelAct);
    connect(panelAct, &QAction::toggled, this, [this](bool on) {
        if (on != m_panelExpanded) // 勾选态已与目标态一致（互相同步）时不再切换
            toggleRightPanel();
    });

    // ---- 设置 ----
    auto *settingsMenu = menuBar()->addMenu(QStringLiteral("设置(&S)"));
    registerAction(QStringLiteral("settings.models"),
                   settingsMenu->addAction(QStringLiteral("模型与处理参数")));
    registerAction(QStringLiteral("settings.subtitle"),
                   settingsMenu->addAction(QStringLiteral("字幕样式")));
    registerAction(QStringLiteral("settings.denoise"),
                   settingsMenu->addAction(QStringLiteral("降噪")));
    registerAction(QStringLiteral("settings.enhance"),
                   settingsMenu->addAction(QStringLiteral("画质增强")));
    registerAction(QStringLiteral("settings.api"),
                   settingsMenu->addAction(QStringLiteral("在线 API")));
    registerAction(QStringLiteral("settings.cards"),
                   settingsMenu->addAction(QStringLiteral("知识卡片")));
    registerAction(QStringLiteral("settings.shortcuts"),
                   settingsMenu->addAction(QStringLiteral("快捷键")));

    // ---- 帮助 ----
    auto *helpMenu = menuBar()->addMenu(QStringLiteral("帮助(&H)"));
    registerAction(QStringLiteral("help.usage"),
                   helpMenu->addAction(QStringLiteral("使用说明"), QKeySequence(Qt::Key_F1)));
    auto *aboutAct = helpMenu->addAction(QStringLiteral("关于"), this, [this]() {
        QMessageBox::about(
            this, QStringLiteral("关于 知映"),
            QStringLiteral("<h3>知映 Knowledge Mapping</h3>"
                           "<p>版本 0.1（开发中）</p>"
                           "<p>智能学习视频分析与复习工具：字幕生成 · 标签导航 · 画质增强 · 知识助手</p>"
                           "<p>使用 Qt 6 + FFmpeg。</p>"));
    });
    registerAction(QStringLiteral("help.about"), aboutAct);
}

void MainWindow::buildToolBar()
{
    // 双层工具栏（类 Web：工具项随层切换整体替换，位置稳定不跳）：
    //   行首层选择器（▶视频层/📄文献层，当前层高亮）+ 层域工具 + 行尾公共区。
    //   ▶视频层工具栏 = 视频域专属（打开/画质/降噪/标签/导出）
    //   📄文献层工具栏 = 文献域专属（添加PDF/联网检索/速读笔记/翻译本页）
    //   公共区（知识助手/知识库）两条都带——跨层能力。
    //   层选择器并入行首（2026-11-14 排版定案）：层与工具的从属关系一眼可见，
    //   原工具栏下方独立切换条取消（省一行竖向空间）。
    auto makeBar = [this](const QString &title, const QString &objectName) {
        auto *bar = addToolBar(title);
        bar->setObjectName(objectName);
        bar->setMovable(false);
        return bar;
    };
    m_videoToolBar = makeBar(QStringLiteral("视频工具栏"), QStringLiteral("videoToolBar"));
    m_litToolBar = makeBar(QStringLiteral("文献工具栏"), QStringLiteral("litToolBar"));

    // ---- 行首层选择器：胶囊分段控件（两钮贴合、左圆右圆、选中金底），
    //      两条栏各一对，状态双向同步（switchWorkLayer 统一回写）----
    auto makeLayerSwitch = [this](QToolBar *bar) {
        // 容器聚拢 spacing=0，两钮贴合成一体（QToolBar spacing 6px 会拆散它们）
        auto *seg = new QWidget(bar);
        seg->setObjectName(QStringLiteral("layerSeg")); // 收窄选择器作用域（R5 UI 审读）
        seg->setStyleSheet(QStringLiteral("#layerSeg { background: transparent; }"));
        auto *segLay = new QHBoxLayout(seg);
        segLay->setContentsMargins(0, 0, 0, 0);
        segLay->setSpacing(0);
        const QString style = QStringLiteral(
            "QToolButton { border:1px solid #3F3F3F; padding:3px 14px;"
            " color:#9E9E9E; background:transparent; font-weight:500; }"
            "QToolButton:hover:!checked { color:#DADADA; background:#3C3F45; }"
            "QToolButton:checked { color:#FFD98A; background:rgba(230,180,90,16%);"
            " border-color:#B98E4A; font-weight:600; }");
        auto *videoBtn = new QToolButton(seg);
        auto *litBtn = new QToolButton(seg);
        for (auto *btn : std::initializer_list<QToolButton *>{ videoBtn, litBtn }) {
            btn->setCheckable(true);
            btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
            btn->setMinimumSize(88, 30); // 与同行工具按钮 30px 基线对齐（UI 规整）
            btn->setStyleSheet(style);
        }
        videoBtn->setStyleSheet(style + QStringLiteral(
            "QToolButton { border-right:none; border-radius:4px 0 0 4px; }"
            "QToolButton:checked { border-radius:4px 0 0 4px; }"));
        litBtn->setStyleSheet(style + QStringLiteral(
            "QToolButton { border-left:none; border-radius:0 4px 4px 0; }"
            "QToolButton:checked { border-radius:0 4px 4px 0; }"));
        videoBtn->setText(QStringLiteral("▶ 视频层"));
        litBtn->setText(QStringLiteral("📄 文献层"));
        videoBtn->setToolTip(QStringLiteral("切换到视频层（播放/识别/标注/导出）"));
        litBtn->setToolTip(QStringLiteral("切换到文献层（文献库/深读/速读/翻译）"));
        connect(videoBtn, &QToolButton::clicked, this, [this] { switchWorkLayer(false); });
        connect(litBtn, &QToolButton::clicked, this, [this] { switchWorkLayer(true); });
        segLay->addWidget(videoBtn);
        segLay->addWidget(litBtn);
        bar->addWidget(seg);
        bar->addSeparator();
        m_layerSwitchPairs.append(qMakePair(videoBtn, litBtn));
    };
    makeLayerSwitch(m_videoToolBar);
    makeLayerSwitch(m_litToolBar);

    auto textButton = [this](QToolBar *bar, const QString &text, const QString &tip,
                             std::function<void()> onClick) {
        auto *btn = new QToolButton(bar);
        btn->setText(text);
        btn->setToolTip(tip);
        btn->setMinimumSize(80, 30);
        btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
        connect(btn, &QToolButton::clicked, this, onClick);
        bar->addWidget(btn);
        return btn;
    };

    // ---- ▶ 视频层工具栏 ----
    auto *openBtn = new QToolButton(m_videoToolBar);
    openBtn->setMinimumSize(90, 30);
    openBtn->setDefaultAction(action(QStringLiteral("file.open")));
    m_videoToolBar->addWidget(openBtn);
    m_videoToolBar->addSeparator();

    auto addToggle = [this](const QString &name, const QString &text) {
        auto *act = new QAction(text, this);
        act->setObjectName(name);
        act->setCheckable(true);
        registerAction(name, act);
        connect(act, &QAction::toggled, this, [text](bool on) {
            Logger::instance().info(QStringLiteral("%1 开关：%2")
                                        .arg(text, on ? QStringLiteral("ON")
                                                      : QStringLiteral("OFF")));
        });
        // 工具栏按钮在 buildToolBar 尾部统一挂（m_videoToolBar 可见性切换不影响 action）
        return act;
    };
    QAction *enhanceAct = addToggle(QStringLiteral("toggle.enhance"), QStringLiteral("画质增强"));
    QAction *denoiseAct = addToggle(QStringLiteral("toggle.denoise"), QStringLiteral("降噪"));
    for (QAction *act : { enhanceAct, denoiseAct }) {
        auto *btn = new QToolButton(m_videoToolBar);
        btn->setDefaultAction(act);
        btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
        m_videoToolBar->addWidget(btn);
    }

    auto *addTagBtn = new QToolButton(m_videoToolBar);
    addTagBtn->setText(QStringLiteral("添加标签"));
    addTagBtn->setToolTip(QStringLiteral("在当前播放时刻添加一个标签（快捷键 B），可写一句话说明"
                                         "为什么记它；进度条上出现同色标记"));
    addTagBtn->setMinimumSize(80, 30);
    addTagBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(addTagBtn, &QToolButton::clicked, this, &MainWindow::addManualClip);
    m_videoToolBar->addWidget(addTagBtn);
    m_videoToolBar->addSeparator();

    auto *exportBtn = new QToolButton(m_videoToolBar);
    exportBtn->setText(QStringLiteral("导出视频"));
    exportBtn->setMinimumSize(80, 30);
    exportBtn->setDefaultAction(action(QStringLiteral("file.export")));
    m_videoToolBar->addWidget(exportBtn);

    // ---- 📄 文献层工具栏 ----
    textButton(m_litToolBar, QStringLiteral("添加 PDF"),
               QStringLiteral("导入文献到全局文献库（自动解析入库）"),
               [this] { emit m_paperLibrary->addPapersRequested(); });
    textButton(m_litToolBar, QStringLiteral("🌐 联网检索"),
               QStringLiteral("打开 AI 助手检索 arXiv / Semantic Scholar 文献"),
               [this] { emit m_paperLibrary->webSearchRequested(); });
    m_litToolBar->addSeparator();
    textButton(m_litToolBar, QStringLiteral("速读笔记"),
               QStringLiteral("对当前打开的文献生成结构化速读笔记（背景/方法/结果/结论）"),
               [this] { dispatchPaperSummarize(); });
    textButton(m_litToolBar, QStringLiteral("翻译本页"),
               QStringLiteral("把当前阅读页翻译成中文，生成原文/译文对照文档"),
               [this] { dispatchPaperTranslate(); });
    m_litToolBar->addSeparator();

    // ---- 公共区（两栏都带）：知识助手 / 知识库 ----
    for (QToolBar *bar : { m_videoToolBar, m_litToolBar }) {
        auto *aiBtn = new QToolButton(bar);
        aiBtn->setText(QStringLiteral("知识助手"));
        aiBtn->setToolTip(QStringLiteral("知识助手：对话（随所在层自动取材）+ 知识库"));
        aiBtn->setMinimumSize(80, 30);
        aiBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
        connect(aiBtn, &QToolButton::clicked, this, &MainWindow::openAssistant);
        bar->addWidget(aiBtn);

        auto *libBtn = new QToolButton(bar);
        libBtn->setText(QStringLiteral("知识库"));
        libBtn->setToolTip(QStringLiteral("知识库：全部知识文档的列表与阅读"));
        libBtn->setMinimumSize(80, 30);
        libBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
        connect(libBtn, &QToolButton::clicked, this, &MainWindow::openKnowledgeLibrary);
        bar->addWidget(libBtn);
    }

    // 默认显视频层工具栏；层切换（switchWorkLayer）负责整体替换
    m_litToolBar->hide();
}

void MainWindow::buildStatusBar()
{
    statusBar()->showMessage(QStringLiteral("就绪"));
}

void MainWindow::wireActions()
{
    connect(action(QStringLiteral("file.open")), &QAction::triggered, this,
            [this]() { chooseOpenVideo(); });
    connect(action(QStringLiteral("tool.assistant")), &QAction::triggered, this,
            &MainWindow::openAssistant);
    // 拖视频文件到画面直接播放（不必拖进课程列表）：单个=直接播；多个=播第一个、
    // 其余照常进课程列表 + 自动字幕（与「打开」同口径的扩展名过滤）
    connect(m_playerWidget, &VideoPlayerWidget::filesDropped, this,
            [this](const QStringList &files) {
                static const QStringList exts = {
                    QStringLiteral("mp4"), QStringLiteral("avi"), QStringLiteral("mkv"),
                    QStringLiteral("mov"), QStringLiteral("wmv"), QStringLiteral("flv"),
                    QStringLiteral("webm"), QStringLiteral("m4v"), QStringLiteral("mpg"),
                    QStringLiteral("mpeg"), QStringLiteral("ts"), QStringLiteral("m2ts"),
                    QStringLiteral("3gp"), QStringLiteral("asf"), QStringLiteral("vob")
                };
                QStringList vids;
                for (const QString &f : files) {
                    const QFileInfo fi(f);
                    if (fi.isFile() && exts.contains(fi.suffix().toLower()))
                        vids << fi.absoluteFilePath();
                }
                if (vids.isEmpty()) {
                    showStatusMessage(QStringLiteral("拖入的不是可播放的视频文件"), 4000);
                    return;
                }
                m_courseList->addPaths(vids);
                openMediaPath(vids.first());
                if (AppSettings::autoRecognizeSubtitles()) {
                    for (const QString &f : vids)
                        startSubtitleGeneration(f, /*quiet=*/true);
                }
                if (vids.size() > 1)
                    showStatusMessage(QStringLiteral("已拖入 %1 个视频，正在播放第一个")
                                          .arg(vids.size()), 4000);
                Logger::instance().info(QStringLiteral("拖放播放：%1（共 %2 个）")
                                            .arg(QFileInfo(vids.first()).fileName())
                                            .arg(vids.size()));
            });
    connect(action(QStringLiteral("file.export")), &QAction::triggered, this,
            &MainWindow::exportVideo);
    connect(action(QStringLiteral("settings.models")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageGeneral); });
    connect(action(QStringLiteral("settings.subtitle")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageSubtitle); });
    connect(action(QStringLiteral("settings.denoise")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageDenoise); });
    connect(action(QStringLiteral("settings.enhance")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageEnhance); });
    connect(action(QStringLiteral("settings.api")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageApi); });
    connect(action(QStringLiteral("settings.cards")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageCards); });
    connect(action(QStringLiteral("settings.shortcuts")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageShortcuts); });
    connect(action(QStringLiteral("help.usage")), &QAction::triggered, this,
            &MainWindow::openHelp);
    connect(action(QStringLiteral("play.toggle")), &QAction::triggered, this,
            [this]() { m_playerWidget->togglePlayPause(); });
}

void MainWindow::wireCourseSignals()
{
    // openMediaPath 带续播覆盖参数（协议跳转用），信号连接走 lambda 只传路径
    connect(m_courseList, &CourseListView::fileActivated, this,
            [this](const QString &path) { openMediaPath(path); });
    connect(m_courseList, &CourseListView::actionRequested, this,
            &MainWindow::handleCourseAction);

    connect(m_playerWidget, &VideoPlayerWidget::statusMessage, this,
            [this](const QString &msg) { statusBar()->showMessage(msg, 6000); });
    connect(m_playerWidget, &VideoPlayerWidget::mediaLoaded, this,
            [this](const QString &path, qint64 ms) {
                statusBar()->showMessage(QStringLiteral("媒体已加载，时长 %1 秒")
                                             .arg(ms / 1000), 5000);
                Logger::instance().info(QStringLiteral("媒体加载完成：%1").arg(path));
                // 续播位置由播放器在 LoadedMedia 时自动恢复（setResumeAfterLoad），此处不再 seek
            });
    connect(m_playerWidget, &VideoPlayerWidget::fullscreenChanged, this,
            [this](bool on) {
                m_fullscreenOn = on; // 全屏中经菜单/快捷键切换右栏应忽略（toggleRightPanel 守卫）
                Logger::instance().info(on ? QStringLiteral("进入全屏") : QStringLiteral("退出全屏"));
            });
}

void MainWindow::chooseOpenVideo()
{
    const QString filter = QStringLiteral(
        "视频文件 (*.mp4 *.avi *.mkv *.mov *.wmv *.flv *.webm *.m4v *.mpg *.mpeg "
        "*.ts *.m2ts *.3gp *.asf *.vob);;所有文件 (*)");
    // 打开与批量导入合一：单选=直接打开播放；多选=一次导入多门课程（列表双击播放）
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("打开/导入视频"), QString(), filter);
    if (files.isEmpty())
        return;
    m_courseList->addPaths(files);
    const bool autoRecog = AppSettings::autoRecognizeSubtitles();
    if (files.size() == 1) {
        // 单选：先播（媒体加载后自动实时字幕），避免“先入队再打开自己”造成两路识别
        openMediaPath(files.first());
        if (autoRecog)
            startSubtitleGeneration(files.first(), /*quiet=*/true); // 当前片实时识别，不入队
    } else {
        // 多选：皆非当前 → 自动识别（入任务队列后台整段）
        if (autoRecog) {
            for (const QString &f : files)
                startSubtitleGeneration(f, /*quiet=*/true);
        }
        Logger::instance().info(QStringLiteral("导入 %1 个视频").arg(files.size()));
        statusBar()->showMessage(QStringLiteral("已导入 %1 个视频，双击列表项开始播放")
                                     .arg(files.size()), 4000);
    }
}

void MainWindow::openMediaPath(const QString &path, qint64 resumeOverrideMs)
{
    if (path.isEmpty())
        return;
    // 队列互斥：该片正被任务队列处理（排队/执行中）→ 阻止切换，提示移除/取消任务后再播
    if (hasActiveTaskFor(path)) {
        showStatusMessage(
            QStringLiteral("%1 正在任务队列中处理，请先在底部「任务队列」移除/取消该任务后再播放")
                .arg(QFileInfo(path).fileName()), 6000);
        Logger::instance().warn(QStringLiteral("已阻止切换到队列处理中的视频：%1").arg(path));
        return;
    }
    // 文件被删除/移动：提示让用户选择是否清除该视频的观看历史，之后不再尝试播放
    if (!QFileInfo::exists(path)) {
        if (HistoryStore::instance().hasRecord(path)) {
            const auto ans = QMessageBox::question(
                this, QStringLiteral("视频文件不存在"),
                QStringLiteral("视频文件不存在（可能已被删除或移动）：\n%1\n\n是否清除该视频的观看历史记录？")
                    .arg(QDir::toNativeSeparators(path)),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
            if (ans == QMessageBox::Yes) {
                HistoryStore::instance().removeRecord(path);
                m_courseList->removePath(path);
                showStatusMessage(QStringLiteral("已清除该视频的历史记录"), 4000);
                Logger::instance().info(QStringLiteral("文件缺失，已清除历史：%1").arg(path));
            } else {
                showStatusMessage(QStringLiteral("保留了该视频的历史记录"), 4000);
            }
        } else {
            showStatusMessage(QStringLiteral("文件不存在，无法播放：%1")
                                  .arg(QFileInfo(path).fileName()), 5000);
        }
        return;
    }

    const bool newlyAdded = !m_courseList->hasPath(path);
    if (newlyAdded)
        m_courseList->addPath(path);
    // 续播位置：协议跳转带时间则用之；否则取上次播放位置（看过片尾的从 0 开始），
    // 交给播放器在 LoadedMedia 时恢复（两段式校验，抗 seek 被后端吞）
    qint64 resumePos = 0;
    if (resumeOverrideMs >= 0) {
        resumePos = resumeOverrideMs;
    } else {
        const HistoryRecord rec = HistoryStore::instance().recordFor(path);
        resumePos = rec.lastPositionMs;
        if (resumePos > 0 && rec.durationMs > 0 && resumePos >= rec.durationMs - 10000)
            resumePos = 0; // 上次已看完：重新播放
    }
    m_playerWidget->setResumeAfterLoad(resumePos);
    if (m_playerWidget->openMedia(path)) {
        addToRecentList(path);
        // 观看历史：记一次打开（mediaLoaded 消费续播位置）
        HistoryStore::instance().noteOpened(path);
        m_pendingResumePos = resumePos;
        refreshCoursePlayedMark(path);
        statusBar()->showMessage(QStringLiteral("正在播放：%1").arg(QFileInfo(path).fileName()), 4000);
    } else {
        m_playerWidget->setResumeAfterLoad(-1);
        m_pendingResumePos = 0;
    }
    syncSubtitlesFor(path);
    // 新加入课程列表的视频：自动开始字幕生成（受“自动识别字幕”开关控制；已生成过的自动跳过）
    if (newlyAdded && AppSettings::autoRecognizeSubtitles())
        startSubtitleGeneration(path, /*quiet=*/true);
}

void MainWindow::onHistorySaveTick()
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty() || !m_playerWidget->hasMedia())
        return;
    if (!m_courseList->hasPath(path))
        return; // 已从课程列表移除的视频不再写历史（防已删记录被节流落盘复活）
    if (!HistoryStore::instance().isAvailable()) // shutdown 后不再写库
        return;
    HistoryStore::instance().recordPosition(path, m_playerWidget->positionMs(),
                                             m_playerWidget->durationMs());
}

void MainWindow::flushHistory()
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty())
        return;
    if (!m_courseList->hasPath(path))
        return; // 已移除的视频不写历史
    if (!HistoryStore::instance().isAvailable())
        return;
    HistoryStore::instance().recordPosition(path, m_playerWidget->positionMs(),
                                             m_playerWidget->durationMs());
}

void MainWindow::refreshCoursePlayedMark(const QString &path)
{
    const HistoryRecord r = HistoryStore::instance().recordFor(path);
    if (r.path.isEmpty()) {
        m_courseList->clearPlayedMark(path);
        return;
    }
    m_courseList->applyPlayed(path, r.lastPositionMs, r.durationMs, r.playCount, r.updatedAt);
}

void MainWindow::restoreHistoryCourses()
{
    const QList<HistoryRecord> records = HistoryStore::instance().all();
    if (records.isEmpty())
        return;
    int shown = 0;
    for (const HistoryRecord &r : records) {
        if (r.path.isEmpty())
            continue;
        if (!m_courseList->hasPath(r.path))
            m_courseList->addPath(r.path);
        // 缺失文件也列出：双击时走 openMediaPath 的「是否清除历史」提示
        m_courseList->applyPlayed(r.path, r.lastPositionMs, r.durationMs,
                                  r.playCount, r.updatedAt);
        ++shown;
    }
    Logger::instance().info(QStringLiteral("已恢复 %1 条观看历史到课程列表").arg(shown));
}

void MainWindow::wireSubtitleSignals()
{
    connect(m_playerWidget, &VideoPlayerWidget::subtitleToggleRequested, this,
            &MainWindow::onSubtitleToggleRequested);

    connect(m_subtitleEditor, &SubtitleEditorWidget::contentChanged, this, [this]() {
        const QString path = m_subtitleEditor->videoPath();
        if (!path.isEmpty() && path == m_playerWidget->currentFilePath())
            m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
        persistSubtitles(path); // 用户编辑/导入 SRT 后即时固化
    });
    connect(m_subtitleEditor, &SubtitleEditorWidget::seekRequested, this,
            [this](qint64 ms) { m_playerWidget->seekToMs(ms); });
    // 字幕面板上的「AI 校对字幕」：手动触发当前/面板所示视频的整片校对
    connect(m_subtitleEditor, &SubtitleEditorWidget::polishRequested, this, [this]() {
        const QString path = m_subtitleEditor->videoPath();
        if (path.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("请先打开一个视频再校对字幕"), 4000);
            return;
        }
        optimizeSubtitles({path});
    });
    // 字幕面板上的「翻译字幕」：当前/面板所示视频入队 Translate 任务（双语）
    connect(m_subtitleEditor, &SubtitleEditorWidget::translateRequested, this, [this]() {
        const QString path = m_subtitleEditor->videoPath();
        if (path.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("请先打开一个视频再翻译字幕"), 4000);
            return;
        }
        translateSubtitles({path});
    });
    // 关键词高亮：填了关键词即自动只给关键词着色（无开关），颜色取「设置→字体」的关键词颜色

    // 字幕面板开关：播放器控制栏「字幕面板」按钮（全屏左边）展开/收起字幕编辑器
    // （收起只是不显示，识别与持久化照常进行）
    connect(m_playerWidget, &VideoPlayerWidget::subtitlePanelToggled, this,
            [this](bool on) { applySubtitlePanelSize(on); });

    // 工具菜单：生成字幕
    connect(action(QStringLiteral("tool.subtitle")), &QAction::triggered, this, [this]() {
        startSubtitleGeneration(m_playerWidget->currentFilePath());
    });
    // 工具菜单：AI 优化字幕（手动校对；可对已保存字幕重跑）
    connect(action(QStringLiteral("tool.polish")), &QAction::triggered, this, [this]() {
        const QString path = m_playerWidget->currentFilePath();
        if (path.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("请先打开一个视频再优化字幕"), 4000);
            return;
        }
        optimizeSubtitles({path});
    });
    // 工具菜单：翻译字幕（双语）——入队 Translate 任务（可反复重跑）
    connect(action(QStringLiteral("tool.translate")), &QAction::triggered, this, [this]() {
        const QString path = m_playerWidget->currentFilePath();
        if (path.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("请先打开一个视频再翻译字幕"), 4000);
            return;
        }
        translateSubtitles({path});
    });

    // 实时字幕：已识别片段写入存储后立即叠加到当前画面（B 站式边看边出），
    // 同时刷新字幕编辑器表格（实时识别的字幕同样可编辑，不再依赖任务队列）
    connect(m_liveSub, &LiveSubtitleController::cuesUpdated, this, [this](const QString &path) {
        if (path == m_playerWidget->currentFilePath() && m_playerWidget->subtitleEnabled())
            m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
        if (path == m_subtitleEditor->videoPath())
            m_subtitleEditor->refreshFromStore();
        m_subCoord->onCuesUpdated(path); // 部分进度周期落盘（20s 一次，协调器内节流）
    });
    connect(m_liveSub, &LiveSubtitleController::stateChanged, m_subCoord,
            &SubtitleCoordinator::onLiveStateChanged);
    // 实时字幕识别完整 → 队列行记“完成”、固化、唤醒等待字幕完整的任务（协调器内处理）
    connect(m_liveSub, &LiveSubtitleController::recognitionComplete, m_subCoord,
            &SubtitleCoordinator::onRecognitionComplete);
    // 助手链式续跑：当前片的字幕补齐走实时识别时，完毕时机是这两个信号
    //（队列路径的触发在 onBatchTaskCompleted）——两路共用同一套链条收发
    connect(m_liveSub, &LiveSubtitleController::recognitionComplete, this,
            [this](const QString &path) { runAssistChain(path, true); });
    connect(m_liveSub, &LiveSubtitleController::recognitionFailed, this,
            [this](const QString &path, const QString &) { runAssistChain(path, false); });
    // 实时识别整片零字幕 = 失败而不是"识别完整"：任务行置失败原因、不置 recognized
    //（保持可重试），并唤醒等待字幕完整的总结/优化任务（它们将以"还没有字幕"自然失败）
    connect(m_liveSub, &LiveSubtitleController::recognitionFailed, m_subCoord,
            &SubtitleCoordinator::onRecognitionFailed);
    // 实时识别与任务队列两个"识别完毕"时机的校对、按块计数与固化：全部由协调器
    // 在其构造函数里接线（TextPolisher 实例也归协调器所有）
    // 切换视频：自动识别开着且字幕显示、新视频无字幕/识别未完整 → 实时识别（部分进度
    // 由控制器按覆盖区间续接，不重复识别已识别部分）；已识别未优化 → 只补跑优化；
    // 已保存（识别+优化完毕）→ 直接调用，什么都不做。字幕关着则停掉实时识别。
    // “自动识别字幕”关闭时打开无字幕视频不再自动起识别（手动入口不受影响）
    connect(m_playerWidget, &VideoPlayerWidget::mediaLoaded, this,
            [this](const QString &path, qint64 dur) {
                if (path.isEmpty())
                    return;
                // 换视频作废在途的对话嵌帧抓帧（旧帧不再补进新对话上下文）
                ++m_assistFrameGen;
                // 讲义对齐缓存重建（页码浮层数据源）+ 查看器/文献层回跳上下文跟随换片
                refreshHandoutAlign();
                if (m_pdfViewer && !m_pdfViewer->pdfPath().isEmpty())
                    m_pdfViewer->setVideoContext(
                        path, PdfDocStore::instance().alignFor(path, m_pdfViewer->pdfPath()));
                if (m_paperLibrary && !m_paperLibrary->openPdfPath().isEmpty())
                    m_paperLibrary->setAlignContext(
                        path, m_paperLibrary->openPdfPath(),
                        PdfDocStore::instance().alignFor(path, m_paperLibrary->openPdfPath()));
                // 字幕决策（装载缓存/续接识别/补优化/无动作）全部在协调器内
                m_subCoord->handleMediaLoaded(path, dur, m_pendingResumePos);
                // 知识地图弹窗实例跟随当前播放视频
                if (m_mapDialogView)
                    m_mapDialogView->setCurrentVideo(path);
                // AI 助手对话窗顶部视频状态行跟随
                updateAssistantVideoHeader();
            });

    // 应用已保存的字幕文字颜色/字号/高亮色
    applySubtitleSettings();
    applyEnhanceSettings();
}

void MainWindow::wireEnhanceSignals()
{
    // 增强/降噪开关（工具栏唯一入口）
    connect(action(QStringLiteral("toggle.enhance")), &QAction::toggled, this, [this](bool on) {
        m_playerWidget->setEnhanceEnabled(on);
        updateStatusBadge();
    });
    // 画质 Agent 状态流转：刷状态栏徽章 + Logger 记录（原因/参数/等价 ffmpeg 链）
    connect(m_playerWidget, &VideoPlayerWidget::enhanceAgentStateChanged, this,
            &MainWindow::onEnhanceAgentStateChanged);
    connect(action(QStringLiteral("toggle.denoise")), &QAction::toggled, this, [this](bool on) {
        m_playerWidget->setDenoiseEnabled(on);
        if (m_taskMgr && !on) {
            // 关降噪：取消该视频排队/执行中的降噪任务（副本已存在时保留，切换由播放器完成）
            const QString cur = m_playerWidget->currentFilePath();
            QList<int> ids;
            for (const TaskItem &t : m_taskMgr->tasks())
                if (t.path == cur && t.op == TaskOp::Denoise)
                    ids << t.id;
            for (int id : ids)
                m_taskMgr->cancelTask(id);
        }
        updateStatusBadge();
    });
    // 降噪副本生成请求 → 任务队列（界面可见、可取消、与画面增强互不冲突）
    connect(m_playerWidget, &VideoPlayerWidget::denoiseCopyRequested, this,
            [this](const QString &path) {
                if (path.isEmpty() || !m_taskMgr)
                    return;
                enqueueTasks({path}, TaskOp::Denoise);
                Logger::instance().info(QStringLiteral("已加入队列生成降噪音频：%1")
                                            .arg(QFileInfo(path).fileName()));
            });

    updateStatusBadge();
}

void MainWindow::wireTaskSignals()
{
    connect(m_taskMgr, &TaskManager::taskCompleted, this,
            &MainWindow::onBatchTaskCompleted);
    // 边识别边叠加：任务队列生成字幕时，已识别的片段实时推到当前播放画面
    connect(m_taskMgr, &TaskManager::subtitlePartial, this, [this](const QString &path) {
        if (path == m_playerWidget->currentFilePath() && m_playerWidget->subtitleEnabled())
            m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
    });
    // SubtitleStore::cuesChanged 此前零订阅（冗余审计发现 7）——接编辑器刷新：
    // 队列翻译收尾/批量识别落库后，编辑器若正显示该视频即刷新（refreshFromStore
    // 自带"编辑中跳过"+增量比对，400ms 高频写入无压力）。画面刷新仍走各自显式链路
    connect(&SubtitleStore::instance(), &SubtitleStore::cuesChanged, this,
            [this](const QString &path) {
                if (path == m_subtitleEditor->videoPath())
                    m_subtitleEditor->refreshFromStore();
            });
    connect(m_taskMgr, &TaskManager::runningChanged, this, [this](bool running) {
        if (running)
            showStatusMessage(QStringLiteral("批量任务执行中…可在任务队列取消"), 5000);
    });
    // 移除实时字幕监视行 → 停掉对应实时识别（数据传输审计修：此前信号零接线，行被
    // 右键移除后识别仍 400ms 写 store，且解锁「等字幕」门造成与翻译/总结并发写错位）
    connect(m_taskMgr, &TaskManager::liveTaskRemoved, this, [this](const QString &path) {
        if (m_liveSub->isActiveFor(path)) {
            m_liveSub->stop();
            Logger::instance().info(
                QStringLiteral("实时字幕监视行被移除，已停止对应实时识别：%1").arg(path));
        }
    });
    // 总结流式增量在对话可见性之外的落点已收敛为知识文档（persistSummary 钩子 upsert）；
    // 面板态的状态同步（排队/生成中）随总览面板移除而不再需要。
}

// 知识内容（双层架构）：知识库（documents）+ 文献层 ↔ 播放器/队列/导出。
void MainWindow::wireKnowledgeSignals()
{
    // ---- 讲义/论文对齐联动（对齐变化 → 页码浮层缓存与查看器/文献层回跳上下文跟随）----
    connect(&PdfDocStore::instance(), &PdfDocStore::changed, this, [this](const QString &video) {
        if (video == m_playerWidget->currentFilePath()) {
            refreshHandoutAlign();
            if (m_pdfViewer && !m_pdfViewer->pdfPath().isEmpty())
                m_pdfViewer->setVideoContext(
                    video, PdfDocStore::instance().alignFor(video, m_pdfViewer->pdfPath()));
            if (m_paperLibrary && !m_paperLibrary->openPdfPath().isEmpty())
                m_paperLibrary->setAlignContext(
                    video, m_paperLibrary->openPdfPath(),
                    PdfDocStore::instance().alignFor(video, m_paperLibrary->openPdfPath()));
        }
    });

    // ---- 播放位置 → 讲义页码浮层（500ms 节流信号；命中对齐区间显示"📄 第 N 页"）----
    connect(m_playerWidget, &VideoPlayerWidget::positionMsChanged, this, [this](qint64 ms) {
        for (const PdfAlignRange &r : m_activeAlign) {
            if (ms >= r.startMs && ms <= r.endMs) {
                m_playerWidget->setHandoutPageText(QStringLiteral("📄 第 %1 页").arg(r.page));
                return;
            }
        }
        m_playerWidget->setHandoutPageText(QString());
    });

    refreshKnowledgeMap(); // 启动先铺一次（导图弹窗懒创建，此处空跑无害）
}

bool MainWindow::hasActiveTaskFor(const QString &path) const
{
    if (path.isEmpty() || !m_taskMgr)
        return false;
    for (const TaskItem &t : m_taskMgr->tasks()) {
        // 实时字幕监视行、内容总结、AI 自动断点、知识点抽取、知识卡片、思维导图（只读型
        // 操作）、降噪音频、AI画质副本（生成期间必须能切回该视频看效果）、优化字幕
        // （只改字幕文本，当前片直跑路径本就是边播边校）不参与播放互斥
        if (t.live || t.op == TaskOp::Summary || t.op == TaskOp::AiClip
            || t.op == TaskOp::Knowledge || t.op == TaskOp::Cards || t.op == TaskOp::Denoise
            || t.op == TaskOp::MindMap || t.op == TaskOp::Keyframes
            || t.op == TaskOp::Quiz || t.op == TaskOp::Remaster || t.op == TaskOp::Polish
            || t.op == TaskOp::Translate)
            continue;
        if (t.path == path
            && (t.state == TaskState::Queued || t.state == TaskState::Running))
            return true;
    }
    return false;
}

// 统一入队入口。两个约定：
//  ① 不切换底部标签页——加任务不再把界面从当前页拽走，要看进度用户自己去「任务队列」；
//  ② 结果一定给出反馈——被跳过（已完成/已在队列）时说明原因，否则点了没反应会像卡死。
int MainWindow::enqueueTasks(const QStringList &paths, TaskOp op, const QString &arg, bool quiet,
                             const QString &note, const QVector<TaskOp> &waitOps)
{
    if (!m_taskMgr || paths.isEmpty())
        return 0;
    const TaskAddResult r = m_taskMgr->addTasks(paths, op, arg, waitOps);
    if (quiet)
        return r.added;
    const QString name = taskOpName(op);
    QString msg;
    if (r.added > 0) {
        msg = QStringLiteral("已加入任务队列：%1（%2 项）").arg(name).arg(r.added);
        if (r.completed > 0)
            msg += QStringLiteral("；%1 项已完成，未重复加入").arg(r.completed);
        if (r.pending > 0)
            msg += QStringLiteral("；%1 项已在队列中").arg(r.pending);
    } else if (r.completed > 0) {
        msg = QStringLiteral("「%1」已完成，未重复加入（可在任务队列右键「清空已完成」后重跑）")
                  .arg(name);
    } else if (r.pending > 0) {
        msg = QStringLiteral("「%1」已在任务队列中").arg(name);
    }
    if (!note.isEmpty())
        msg = msg.isEmpty() ? note : msg + QStringLiteral("（%1）").arg(note);
    if (!msg.isEmpty())
        showStatusMessage(msg, 6000);
    return r.added;
}

// 助手链式续跑触发（字幕完毕的两个时机共用）：队列字幕任务完成（onBatchTaskCompleted）
// 与当前片实时识别完成/失败（LiveSubtitleController 信号）。无论成败都取走链条：
// 失败不清理会"迟到复活"——之后同路径任何一次字幕成功都会突然执行很久前欠下的动作。
// 另守卫：续跑走的是"当前播放视频"的路径，用户已切走则不执行
//（否则会把 A 视频的动作做到 B 视频上）。
void MainWindow::runAssistChain(const QString &path, bool ok)
{
    if (!m_assistChain.contains(path))
        return;
    const AgentCommand followUp = m_assistChain.take(path);
    if (!m_assistant)
        return;
    if (!ok) {
        m_assistant->appendSystemMessage(
            QStringLiteral("✗ 字幕识别失败，已取消后续的「%1」；需要的话等识别可用后再说一次。")
                .arg(agentActionName(followUp.action)));
        return;
    }
    if (path != m_playerWidget->currentFilePath()) {
        m_assistant->appendSystemMessage(
            QStringLiteral("✓ 字幕识别完成，但你已切换到其他视频，没有继续「%1」；需要的话再说一次。")
                .arg(agentActionName(followUp.action)));
        return;
    }
    m_assistant->appendSystemMessage(
        QStringLiteral("✓ 字幕识别完成，继续执行「%1」…").arg(agentActionName(followUp.action)));
    AgentCommand cont = followUp;
    cont.reply.clear(); // 续跑回执按当时入队结果现组，不沿用"缺字幕"旧文案
    dispatchAssistantCommand(cont);
}

void MainWindow::onBatchTaskCompleted(int id, const QString &path, TaskOp op, bool ok,
                                      const QString &message, const QString &resultText)
{
    Q_UNUSED(id);
    const QString name = QFileInfo(path).fileName();
    // AI 助手回执：知识类任务结束 → 对话窗系统消息（窗未创建则跳过）
    assistantTaskNote(path, op, ok, message);
    // AI 助手链式续跑：字幕完毕的两个时机（队列任务完成 / 当前片实时识别完成）
    // 统一走 runAssistChain
    if (op == TaskOp::Subtitle)
        runAssistChain(path, ok);
    if (op == TaskOp::Denoise) {
        // 降噪副本就绪：若降噪仍开着且仍在播该视频 → 无缝换源；失败则继续原声
        if (ok)
            m_playerWidget->applyDenoiseCopyIfActive(path);
        else
            showStatusMessage(QStringLiteral("音频降噪处理失败，继续播放原声"), 5000);
        Logger::instance().info(QStringLiteral("生成降噪音频%1：%2 — %3")
                                    .arg(ok ? QStringLiteral("完成") : QStringLiteral("失败"))
                                    .arg(name, message));
        return;
    }
    if (op == TaskOp::Remaster) {
        // AI画质副本就绪：若画质增强开着且仍在播该视频 → 无缝换到重制版（实时链旁路）
        if (ok && action(QStringLiteral("toggle.enhance"))->isChecked())
            m_playerWidget->applyRemasterCopyIfActive(path);
        else if (ok)
            showStatusMessage(QStringLiteral("AI画质副本已生成，开启「画质增强」后自动使用"), 6000);
        else
            showStatusMessage(QStringLiteral("AI画质副本生成失败：%1").arg(message), 8000);
        Logger::instance().info(QStringLiteral("生成AI画质副本%1：%2 — %3")
                                    .arg(ok ? QStringLiteral("完成") : QStringLiteral("失败"))
                                    .arg(name, message));
        return;
    }
    if (op == TaskOp::ParsePdf) {
        // 讲义解析完成：状态栏提示 + 日志（讲义面板由 PdfDocStore::pdfChanged 自动刷新，
        // 对齐已在任务内自动跑过；页码浮层缓存随之重建）
        if (ok) {
            showStatusMessage(QStringLiteral("讲义解析完成：%1").arg(message), 5000);
            refreshHandoutAlign();
            if (m_pdfViewer && !m_pdfViewer->pdfPath().isEmpty()
                && path == m_playerWidget->currentFilePath())
                m_pdfViewer->setVideoContext(
                    path, PdfDocStore::instance().alignFor(path, m_pdfViewer->pdfPath()));
        } else {
            showStatusMessage(QStringLiteral("讲义解析失败：%1").arg(message), 8000);
        }
        Logger::instance().info(QStringLiteral("解析 PDF%1：%2 — %3")
                                    .arg(ok ? QStringLiteral("完成") : QStringLiteral("失败"))
                                    .arg(name, message));
        return;
    }
    if (op == TaskOp::Summary) {
        // 内容总结成稿：persistSummary 钩子已同步 upsert 知识文档（知识库自动刷新）
        if (ok) {
            persistSummary(path, resultText);
            // 知识地图自动链①：总结成稿 → 若未配 Key 则跳过；静默入队「抽取知识点」
            // （其完成后再接②「生成思维导图」）。Knowledge 可重跑（整批替换语义）：
            // 总结重生成后旧知识点过时，重跑即刷新
            if (aiClipAvailable() && m_courseList->hasPath(path))
                enqueueTasks({path}, TaskOp::Knowledge, QString(), true);
        }
        Logger::instance().info(
            QStringLiteral("内容总结%1：%2 — %3").arg(ok ? "完成" : "失败").arg(name).arg(message));
        return;
    }
    if (!ok) {
        Logger::instance().warn(
            QStringLiteral("批量%1失败：%2 — %3").arg(taskOpName(op)).arg(name).arg(message));
        showStatusMessage(QStringLiteral("批量%1失败：%2").arg(taskOpName(op)).arg(name), 5000);
        return;
    }
    // 字幕/断点写的是各自的存储；若是当前播放的视频，字幕还需手动同步到视图
    const bool isCurrent = path == m_playerWidget->currentFilePath();
    if (op == TaskOp::Subtitle && isCurrent)
        syncSubtitlesFor(path);
    // 识别完成 = “识别完毕” → 固化成稿。AI 校对已改为手动入口，这里不再自动触发；
    // 只有当用户手动排了「优化字幕」任务在队列里时，才把“已保存”留到该任务完成。
    if (ok && op == TaskOp::Subtitle) {
        SubtitleStore::instance().setRecognized(path, true);
        bool polishPending = false;
        if (m_taskMgr) {
            for (const TaskItem &t : m_taskMgr->tasks()) {
                if (t.path == path && t.op == TaskOp::Polish
                    && (t.state == TaskState::Queued || t.state == TaskState::Running)) {
                    polishPending = true;
                    break;
                }
            }
        }
        if (!polishPending)
            SubtitleStore::instance().setComplete(path, true); // 无优化可跑：识别完即已保存
        if (m_courseList->hasPath(path))
            persistSubtitles(path);
        else
            SubtitleStore::instance().removeCues(path);
        // 自动翻译（默认关）：批量识别完成即按设置入队翻译（双语）
        if (AppSettings::translateAutoAfterRecognize() && m_courseList->hasPath(path)
            && SubtitleTranslator::available())
            enqueueTasks({path}, TaskOp::Translate, QString(), true);
    }
    // 队列优化任务完成 = 识别+优化都完毕 → 标记“已保存/已校对”并固化成稿
    if (ok && op == TaskOp::Polish) {
        SubtitleStore::instance().setRecognized(path, true);
        SubtitleStore::instance().setComplete(path, true);
        SubtitleStore::instance().setPolished(path, true); // 校对已跑过，重开不再补跑
        persistSubtitles(path);
        if (path == m_playerWidget->currentFilePath())
            syncSubtitlesFor(path); // 校对文本已写回存储，同步当前画面/编辑器
        // 自动翻译（默认关）：文本已校对定型 → 旧译文过时，按设置自动重翻
        if (AppSettings::translateAutoAfterRecognize() && m_courseList->hasPath(path)
            && SubtitleTranslator::available())
            enqueueTasks({path}, TaskOp::Translate, QString(), true);
    }
    // 翻译任务完成：译文已在任务收尾写回存储 → 固化成稿（含 tr）+ 同步画面/编辑器
    if (ok && op == TaskOp::Translate) {
        if (m_courseList->hasPath(path))
            persistSubtitles(path);
        if (path == m_playerWidget->currentFilePath())
            syncSubtitlesFor(path);
        Logger::instance().info(
            QStringLiteral("翻译字幕完成：%1 — %2").arg(name, message));
    }
    // 双层架构：知识类任务产物（卡片/知识点/导图/关键画面/自测题）完成即刷新对应
    // 知识文档（DocumentStore 按 store 内当前状态组装 upsert；知识库自动收到 changed）
    if (ok && (op == TaskOp::Cards || op == TaskOp::Knowledge || op == TaskOp::MindMap
               || op == TaskOp::Keyframes || op == TaskOp::Quiz))
        DocumentStore::instance().refreshDerivedDocumentsFor(path);
    // 知识卡片生成完成：开着"自动导出"则直接同步到 Obsidian（手动导出经面板按钮）
    if (ok && op == TaskOp::Cards && AppSettings::autoExportCards())
        exportCardsToObsidian(path);
    // 知识地图自动链②：知识点就绪 → 静默入队「生成思维导图」（材料=总结+知识点+卡片+断点，
    // 缺材料时任务会以明确原因失败，不打断队列）。该视频已有导图任务在排队/执行则不重复加
    if (ok && op == TaskOp::Knowledge && aiClipAvailable() && m_courseList->hasPath(path)) {
        bool mindMapQueued = false;
        for (const TaskItem &t : m_taskMgr->tasks()) {
            if (t.path == path && t.op == TaskOp::MindMap
                && (t.state == TaskState::Queued || t.state == TaskState::Running)) {
                mindMapQueued = true;
                break;
            }
        }
        if (!mindMapQueued)
            enqueueTasks({path}, TaskOp::MindMap, QString(), true);
    }
    Logger::instance().info(
        QStringLiteral("批量%1完成：%2 — %3").arg(taskOpName(op)).arg(name).arg(message));
    showStatusMessage(QStringLiteral("批量%1完成：%2").arg(taskOpName(op)).arg(name), 4000);
}

void MainWindow::exportVideo()
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个要导出的视频"), 5000);
        return;
    }
    ExportDialog dlg(path, m_playerWidget->durationMs(), this);
    // 导出联动：画质增强滤镜串与播放所见一致（智能模式=Agent 参数，手动模式=四段滑杆）；
    // 仅导出对象就是当前播放视频时提供，否则对话框退回默认增强
    dlg.setEnhanceChainProvider([this, path]() {
        return path == m_playerWidget->currentFilePath() ? m_playerWidget->enhanceFfmpegChain()
                                                         : QString();
    });
    // 真链参数（勾「画质增强」时走 Remaster 管线，OpenCV 全分辨率逐帧所见即所得）：
    // 同样仅当前播放视频提供快照；导出别的视频时由管线内 Agent 全片自动调参
    dlg.setEnhanceParamsProvider([this, path]() {
        return path == m_playerWidget->currentFilePath()
                   ? m_playerWidget->currentEnhanceOptions()
                   : VideoFx::Options{};
    });
    dlg.exec();
}

void MainWindow::openSettings(SettingsDialog::Page page)
{
    // 汇总全部已注册动作的快捷键，供「快捷键」页展示
    QList<ShortcutRow> rows;
    auto it = m_actions.constBegin();
    for (; it != m_actions.constEnd(); ++it) {
        QAction *a = it.value();
        if (!a)
            continue;
        const QString key = a->shortcut().toString();
        if (key.isEmpty())
            continue;
        ShortcutRow r;
        r.action = a->text().isEmpty() ? it.key() : a->text();
        r.key = key;
        r.description = it.key();
        rows.append(r);
    }
    // 播放器内快捷键不是 QAction（不进菜单），手动补进表里便于查阅
    {
        ShortcutRow left;
        left.action = QStringLiteral("快退");
        left.key = QStringLiteral("←");
        left.description = QStringLiteral("play.seekBack（步长见设置，5~30 秒）");
        rows.append(left);
        ShortcutRow right;
        right.action = QStringLiteral("快进");
        right.key = QStringLiteral("→");
        right.description = QStringLiteral("play.seekFwd（步长见设置，5~30 秒）");
        rows.append(right);
        ShortcutRow volUp;
        volUp.action = QStringLiteral("音量 +10%");
        volUp.key = QStringLiteral("↑（全屏）");
        volUp.description = QStringLiteral("fs.volumeUp");
        rows.append(volUp);
        ShortcutRow volDown;
        volDown.action = QStringLiteral("音量 -10%");
        volDown.key = QStringLiteral("↓（全屏）");
        volDown.description = QStringLiteral("fs.volumeDown");
        rows.append(volDown);
    }
    SettingsDialog dlg(rows, this);
    // 打开时按实际微调状态初始化跟随：已有微调偏移 → 滑杆以用户值为准不被 AI 覆盖
    dlg.setFollowAgentInitial(!m_playerWidget->hasEnhanceUserOffsets());
    // 画质 Agent 实时状态来源（「画质」页 0.5s 轮询展示当前状态/参数/等价滤镜）
    dlg.setAgentStatusProvider([this]() { return m_playerWidget->enhanceAgentStatusText(); });
    // 画质预览：原帧取播放器最近一帧，智能模式参数取 Agent 实际输出
    dlg.setEnhancePreviewSourceProvider([this]() { return m_playerWidget->lastRawFrame(); });
    dlg.setAgentOptionsProvider([this]() { return m_playerWidget->enhanceAgentOptions(); });
    connect(&dlg, &SettingsDialog::settingsApplied, this, [this, &dlg]() {
        // 新设置(字幕颜色/字号、画质增强各段等)立即生效
        applySubtitleSettings();
        // 用户动过画质滑杆 → 本次保存携带微调偏移（AI 冻结基调+偏移）；记录各段触摸标记
        m_pendingEnhanceOffsets = dlg.userTouchedStages();
        for (int i = 0; i < 4; ++i)
            m_enhanceStageTouched[i] = dlg.stageTouched(i);
        // 「恢复全自动」→ 清除微调偏移，回到 AI 全自动
        if (dlg.autoRestoreRequested())
            m_playerWidget->clearEnhanceUserOffsets();
        applyEnhanceSettings();
        // 微调后的偏好样本回存
        {
            QSettings s;
            s.setValue(QStringLiteral("enhance/prefSamples"),
                       m_playerWidget->enhancePreferenceJson());
        }
        showStatusMessage(QStringLiteral("设置已保存"), 4000);
        Logger::instance().info(QStringLiteral("设置已更新"));
    });
    // 降噪算法/强度/模型有变化：开启降噪播放时对当前视频立即重建副本并换源
    connect(&dlg, &SettingsDialog::denoiseSettingsChanged, this,
            &MainWindow::onDenoiseSettingsChanged);
    dlg.selectPage(page);
    dlg.exec();
}

// 降噪设置保存且降噪开着时：当前视频按新配置立即重建降噪副本。
// 副本缓存键含配置指纹（denoisepreset.cpp），设置一变旧键即失效——
// 先换回原声并删掉在播的旧副本，再作废旧配置的在途生成任务（避免任务去重挡住重建），
// 最后按新配置入队；完成后 applyDenoiseCopyIfActive 自动无缝换到新副本。
void MainWindow::onDenoiseSettingsChanged()
{
    QAction *tg = action(QStringLiteral("toggle.denoise"));
    if (!tg || !tg->isChecked())
        return; // 降噪未开：下次开启/打开视频自然按新配置生成
    const QString cur = m_playerWidget->currentFilePath();
    if (cur.isEmpty())
        return; // 没有加载视频：无需重建
    m_playerWidget->invalidateDenoiseCopy();
    QList<int> stale;
    const QList<TaskItem> &tasks = m_taskMgr->tasks();
    for (const TaskItem &t : tasks)
        if (t.path == cur && t.op == TaskOp::Denoise
            && (t.state == TaskState::Queued || t.state == TaskState::Running))
            stale << t.id;
    for (int id : stale)
        m_taskMgr->cancelTask(id); // 旧配置在途生成作废（排队移除/运行中杀进程）
    enqueueTasks({cur}, TaskOp::Denoise, QString(), false,
                 QStringLiteral("降噪设置已更改，重建副本"));
}

void MainWindow::openHelp()
{
    HelpDialog dlg(this);
    dlg.exec();
}


void MainWindow::updateStatusBadge()
{
    QStringList parts;
    if (action(QStringLiteral("toggle.enhance")) && action(QStringLiteral("toggle.enhance"))->isChecked()) {
        // 智能 Agent 模式下展示状态机所处状态；未加载视频不进行调整，明示"待视频"
        if (m_enhanceAgentMode) {
            if (!m_playerWidget->hasMedia())
                parts << QStringLiteral("画质Agent·待视频");
            else if (m_enhanceAgentState == 1)
                parts << QStringLiteral("画质Agent·已锁定");
            else
                parts << QStringLiteral("画质Agent·评估中");
        } else {
            parts << QStringLiteral("画质增强");
        }
    }
    if (action(QStringLiteral("toggle.denoise")) && action(QStringLiteral("toggle.denoise"))->isChecked())
        parts << QStringLiteral("降噪");
    m_playerWidget->setBadgeText(parts.join(QStringLiteral(" · ")));
    // Agent 详情（触发原因/当前参数/等价 ffmpeg 链）挂在徽章 tooltip 上
    if (!m_enhanceAgentSummary.isEmpty())
        m_playerWidget->setBadgeToolTip(m_enhanceAgentSummary);
}

// 画质 Agent 状态流转（播放器队列回 GUI）：徽章 + 日志
void MainWindow::onEnhanceAgentStateChanged(int state, const QString &summary)
{
    m_enhanceAgentState = state;
    m_enhanceAgentSummary = summary;
    Logger::instance().info(QStringLiteral("画质Agent：%1").arg(summary));
    updateStatusBadge();
}

void MainWindow::wireClipSignals()
{
    // 载入媒体 / 切库后同步断点视图
    connect(m_playerWidget, &VideoPlayerWidget::mediaLoaded, this, [this](const QString &path, qint64) {
        syncClipsFor(path);
    });

    // 断点数据变化 -> 更新进度条金色标记（仅当前播放视频）
    connect(&ClipStore::instance(), &ClipStore::clipsChanged, this, [this](const QString &path) {
        if (path == m_playerWidget->currentFilePath())
            rebuildClipMarkers(path);
    });

    // 底部断点管理面板
    connect(m_clipMgr, &ClipManagerWidget::keywordDetectRequested, this,
            &MainWindow::detectClipKeywords);
    connect(m_clipMgr, &ClipManagerWidget::aiClipRequested, this,
            [this](const QString &guidance) {
                enqueueAiClip(m_playerWidget->currentFilePath(), guidance);
            });
    connect(m_clipMgr, &ClipManagerWidget::jumpRequested, this, &MainWindow::handleClipJump);

    // 播放器实时场景 -> 新增场景断点
    connect(m_playerWidget, &VideoPlayerWidget::sceneClipCandidate, this,
            &MainWindow::onSceneClipCandidate);

    // 菜单/工具栏
    connect(action(QStringLiteral("tool.library")), &QAction::triggered, this,
            &MainWindow::openKnowledgeLibrary);
    connect(action(QStringLiteral("tool.detect")), &QAction::triggered, this,
            [this]() { detectClipKeywords(QString()); });
    connect(action(QStringLiteral("play.prevClip")), &QAction::triggered, this,
            [this]() { jumpToClip(false); });
    connect(action(QStringLiteral("play.nextClip")), &QAction::triggered, this,
            [this]() { jumpToClip(true); });
    connect(action(QStringLiteral("play.addClip")), &QAction::triggered, this,
            &MainWindow::addManualClip);
    // 全屏下按 B：播放器发信号转入同一加断点逻辑
    connect(m_playerWidget, &VideoPlayerWidget::addMarkerRequested, this,
            &MainWindow::addManualClip);
    // 全屏 Ctrl+←/→：上一/下一标签（全屏窗口收不到主窗口菜单快捷键，经播放器转发）
    connect(m_playerWidget, &VideoPlayerWidget::clipJumpRequested, this,
            [this](bool next) { jumpToClip(next); });
}

void MainWindow::syncClipsFor(const QString &path)
{
    ClipStore::instance().loadClips(path); // 从本地 SQL 载入断点标签（内存无缓存时）
    m_clipMgr->setVideoPath(path);
    rebuildClipMarkers(path);
}

void MainWindow::rebuildClipMarkers(const QString &path)
{
    if (path != m_playerWidget->currentFilePath() || path.isEmpty()) {
        m_playerWidget->setClipMarkers({});
        syncKeySegments(path); // 清空画质 Agent 的重点片段
        return;
    }
    QVector<ClipMarker> markers;
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    markers.reserve(clips.size());
    for (const Clip &c : clips) {
        ClipMarker mk;
        mk.startMs = c.start;
        mk.type = static_cast<int>(c.type);
        mk.label = c.label;
        mk.color = clipDisplayColor(c, AppSettings::clipMarkerColor()); // 类型色与面板重合
        markers << mk;
    }
    m_playerWidget->setClipMarkers(markers);
    syncKeySegments(path);
}

// 画质 Agent 协作接口：断点库 → 重点片段区间（与"结合断点画面总结"同口径：
// 只取 AI 自动断点与手动断点；时刻型断点按 start 起 60s 窗口，展开在 Agent 内做）
void MainWindow::syncKeySegments(const QString &path)
{
    QVector<QPair<qint64, qint64>> segs;
    if (!path.isEmpty() && path == m_playerWidget->currentFilePath()) {
        const QVector<Clip> clips = ClipStore::instance().clips(path);
        segs.reserve(clips.size());
        for (const Clip &c : clips) {
            if (!c.enabled || (c.type != Clip::Manual && c.type != Clip::Ai))
                continue;
            segs.append({ c.start, c.isRange() ? c.end : c.start });
        }
    }
    m_playerWidget->setKeySegments(segs);
}

void MainWindow::addManualClip()
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty() || m_playerWidget->durationMs() <= 0) {
        showStatusMessage(QStringLiteral("请先打开并播放视频，再添加标签"));
        return;
    }
    const qint64 pos = qBound<qint64>(0, m_playerWidget->positionMs(),
                                      m_playerWidget->durationMs() - 1);
    // 附近已有断点则不重复
    const QVector<Clip> existing = ClipStore::instance().clips(path);
    for (const Clip &c : existing) {
        if (qAbs(c.start - pos) < 1500) {
            showStatusMessage(QStringLiteral("该位置附近（1.5s 内）已有标签"));
            return;
        }
    }
    // 标签=为什么记这个断点：添加时就地输入（默认"无"，之后也可在断点面板双击标签列直接改）
    bool ok = false;
    QString label = QInputDialog::getText(
        this, QStringLiteral("添加标签"),
        QStringLiteral("标签说明（为什么记这个标签，可留空）："), QLineEdit::Normal,
        QStringLiteral("无"), &ok);
    if (!ok)
        return; // 取消添加
    label = label.trimmed();
    if (label.isEmpty())
        label = QStringLiteral("无");
    Clip clip;
    clip.start = pos;
    clip.end = 0;
    clip.type = Clip::Manual;
    clip.label = label;
    ClipStore::instance().addClip(path, clip);
    Logger::instance().info(QStringLiteral("新增手动标签 @ %1（%2）").arg(clipHms(pos), label));
    showStatusMessage(QStringLiteral("已添加标签 @ %1").arg(clipHms(pos)));
}

void MainWindow::runClipKeywords(const QString &path, const QString &keywordText)
{
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频"));
        return;
    }
    if (!SubtitleStore::instance().hasCues(path)) {
        showStatusMessage(QStringLiteral("该视频没有字幕，无法做关键词/段落检测"));
        Logger::instance().warn(QStringLiteral("断点检测被跳过：无字幕 %1").arg(path));
        return;
    }
    // 字面关键词匹配 / 段落空档切分（本地，无 AI；AI 自动断点走单独的「AI 自动断点」按钮）
    if (m_taskMgr) {
        // 断点类任务可反复检测：完成后仍可再次入队
        enqueueTasks({path}, TaskOp::Clip, keywordText, false, QFileInfo(path).fileName());
        Logger::instance().info(QStringLiteral("标签检测入队（字面关键词/段落模式）：%1")
                                    .arg(QFileInfo(path).fileName()));
    }
}

void MainWindow::detectClipKeywords(const QString &keywordText)
{
    runClipKeywords(m_playerWidget->currentFilePath(), keywordText);
}

bool MainWindow::aiClipAvailable() const
{
    return !AppSettings::llmApiKey().isEmpty(); // AI 自动断点走云端 API
}

void MainWindow::enqueueAiClip(const QString &path, const QString &guidance)
{
    if (!m_taskMgr)
        return;
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频"), 4000);
        return;
    }
    if (!SubtitleStore::instance().hasCues(path)) {
        showStatusMessage(QStringLiteral("该视频还没有字幕，先识别字幕再做 AI 自动标签"), 4000);
        return;
    }
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("未配置在线 API Key，无法 AI 自动标签"), 4000);
        return;
    }
    // 关键词框内容作为「关注点」引导 AI（空=自动按题目/知识点切分）
    // 断点类任务可反复检测：完成后仍可再次入队
    enqueueTasks({path}, TaskOp::AiClip, guidance, false, QFileInfo(path).fileName());
}

void MainWindow::enqueueKnowledge(const QString &path)
{
    if (!m_taskMgr)
        return;
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频"), 4000);
        return;
    }
    if (!SubtitleStore::instance().hasCues(path)) {
        showStatusMessage(QStringLiteral("该视频还没有字幕，先识别字幕再抽取知识点"), 4000);
        return;
    }
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("未配置在线 API Key，无法抽取知识点"), 4000);
        return;
    }
    enqueueTasks({path}, TaskOp::Knowledge, QString(), false, QFileInfo(path).fileName());
}

// ---- 知识地图（思维导图弹窗） ----

// 导图弹窗数据跟随：跟随当前播放视频（顶部控件行已拆除，2026-10-18 用户定案——
// 生成/补全走 AI 助手对话）。导图内容自 MindMapStore 读取自刷新。
void MainWindow::refreshKnowledgeMap()
{
    if (m_mapDialogView)
        m_mapDialogView->setCurrentVideo(m_playerWidget->currentFilePath());
}

// 知识地图跳转：当前片直接 seek；其他片带续播覆盖打开（两段式恢复机制保证落点准确）
void MainWindow::handleKnowledgeJump(const QString &path, qint64 ms)
{
    if (path.isEmpty())
        return;
    if (path == m_playerWidget->currentFilePath()) {
        m_playerWidget->seekToMs(ms);
        return;
    }
    if (hasActiveTaskFor(path)) {
        showStatusMessage(QStringLiteral("%1 正在任务队列中处理，稍后再跳转")
                              .arg(QFileInfo(path).fileName()), 5000);
        return;
    }
    openMediaPath(path, qMax<qint64>(0, ms));
}

// 「放大」：非模态大窗内嵌同款知识地图页（纯查看：跟随当前播放视频，右键可手动编辑；
// 生成/补全入口在 AI 助手对话——顶部控件行已按 2026-10-18 用户定案拆除）。
// 懒创建 + WA_DeleteOnClose；打开时同步数据，之后随各 Store 的 changed 信号自动刷新。
void MainWindow::showMapDialog()
{
    if (!m_mapDialog) {
        m_mapDialog = new QDialog(this, Qt::Window);
        m_mapDialog->setAttribute(Qt::WA_DeleteOnClose);
        m_mapDialog->setWindowTitle(QStringLiteral("知识地图 — 知映"));
        // 手动缩窗口的尺寸下限（画布太小没法看，统计行+滚动条会挤没）
        m_mapDialog->setMinimumSize(QSize(880, 560));
        auto *lay = new QVBoxLayout(m_mapDialog);
        lay->setContentsMargins(0, 0, 0, 0);
        m_mapDialogView = new KnowledgeMapWidget(m_mapDialog);
        lay->addWidget(m_mapDialogView);
        connect(m_mapDialogView, &KnowledgeMapWidget::jumpRequested, this,
                &MainWindow::handleKnowledgeJump);
        connect(m_mapDialog, &QDialog::destroyed, this, [this]() {
            m_mapDialog = nullptr;
            m_mapDialogView = nullptr;
        });
    }
    refreshKnowledgeMap(); // 打开即铺最新数据（含视频下拉）
    m_mapDialogView->setCurrentVideo(m_playerWidget->currentFilePath());
    if (!m_mapDialog->isVisible()) {
        // 固定默认尺寸打开（2026-10-18 用户定案：不默认最大化，还原也不塌到
        // 布局最小值）；屏幕可用区放不下时夹紧到屏内。弹窗 WA_DeleteOnClose，
        // 每次打开都回到这个默认值。
        QSize sz(1200, 760);
        if (QScreen *sc = m_mapDialog->screen())
            sz = sz.boundedTo(sc->availableGeometry().size() - QSize(80, 120));
        m_mapDialog->resize(sz);
        m_mapDialog->show();
    } else {
        m_mapDialog->raise();
    }
}

// 知识视图常驻 AI 助手窗口右侧（openAssistant：左对话+右知识五视图，无独立知识窗口）。

void MainWindow::enqueueCards(const QString &path)
{
    if (!m_taskMgr)
        return;
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频"), 4000);
        return;
    }
    if (!SubtitleStore::instance().hasCues(path)) {
        showStatusMessage(QStringLiteral("该视频还没有字幕，先识别字幕再生成知识卡片"), 4000);
        return;
    }
    if (AppSettings::llmApiKey().isEmpty()) {
        showStatusMessage(QStringLiteral("未配置在线 API Key，无法生成知识卡片"), 4000);
        return;
    }
    // 可重跑任务（整批替换语义），入队返回 0 只会是"已在队列"
    enqueueTasks({path}, TaskOp::Cards, QString(), false, QFileInfo(path).fileName());
}

// 知识卡片增量导出到 Obsidian Vault（纯本地文件操作，GUI 线程直跑：几十个文件的
// 写入在毫秒级）。结果（新写/更新/清理/跳过条数或错误原因）经状态栏与日志反馈。
void MainWindow::exportCardsToObsidian(const QString &path)
{
    if (path.isEmpty())
        return;
    if (!ObsidianExport::configured()) {
        showStatusMessage(QStringLiteral("未设置 Markdown 笔记库目录（设置 → 知识卡片）"), 5000);
        return;
    }
    const ObsidianExport::Result r = ObsidianExport::exportVideo(path);
    if (!r.errors.isEmpty()) {
        showStatusMessage(QStringLiteral("导出笔记库失败：%1").arg(r.errors.first()), 6000);
        Logger::instance().warn(QStringLiteral("笔记库导出失败：%1 — %2")
                                    .arg(QFileInfo(path).fileName(), r.errors.join(QStringLiteral("；"))));
        return;
    }
    const QString msg = QStringLiteral("已同步到 Markdown 笔记库：新增 %1、更新 %2、清理 %3、未变 %4")
                            .arg(r.written)
                            .arg(r.updated)
                            .arg(r.removed)
                            .arg(r.skipped);
    showStatusMessage(msg, 6000);
    Logger::instance().info(
        QStringLiteral("笔记库导出（%1）：%2").arg(QFileInfo(path).fileName(), msg));
}

// 知识文档整合导出：总结+卡片+知识地图+术语索引 → 用户选定位置的单个 Markdown 文件。
// 对话框默认打开在视频所在目录（用户要求"在内容的目录处选择位置"），文件名建议"<视频名>_知映文档.md"。
void MainWindow::exportMergedDocument(const QString &path)
{
    if (path.isEmpty())
        return;
    const DocExport::Content doc = DocExport::buildDocument(path);
    if (!doc.hasContent) {
        showStatusMessage(QStringLiteral("该视频还没有可导出的内容（先生成总结或知识卡片）"), 5000);
        return;
    }
    const QFileInfo fi(path);
    const QString suggested = QDir(fi.absolutePath()).filePath(
        fi.completeBaseName() + QStringLiteral("_知映文档.md"));
    const QString file = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出整合文档"), suggested, QStringLiteral("Markdown 文件 (*.md)"));
    if (file.isEmpty())
        return;
    if (!DocExport::writeFile(file, doc.markdown)) {
        showStatusMessage(QStringLiteral("整合文档导出失败：无法写入文件"), 6000);
        Logger::instance().warn(
            QStringLiteral("知识文档导出失败（%1）：%2").arg(QFileInfo(path).fileName(), file));
        return;
    }
    // 关键画面缩略图随文档拷到 <保存目录>/thumbs/（相对引用 → Obsidian 导入即完整）
    const int imgs = DocExport::exportKeyframeAssets(path, QFileInfo(file).absolutePath());
    showStatusMessage(
        QStringLiteral("已导出整合文档：%1%2")
            .arg(QDir::toNativeSeparators(file),
                 imgs > 0 ? QStringLiteral("（含 %1 张关键画面）").arg(imgs) : QString()),
        6000);
    Logger::instance().info(QStringLiteral("知识文档导出（%1）：%2%3")
                                .arg(QFileInfo(path).fileName(),
                                     QDir::toNativeSeparators(file),
                                     imgs > 0 ? QStringLiteral(" +%1 图").arg(imgs) : QString()));
}

// zhiying:// 协议跳转：解析链接里的视频与时间，打开并定位（Obsidian 卡片回跳入口）。
// video 可以是绝对路径，也可以只是文件名（按文件名在课程列表+历史里模糊匹配）。
void MainWindow::openJumpUrl(const QString &url)
{
    QString video;
    qint64 tSec = 0;
    if (!ProtocolLink::parseJumpUrl(url, &video, &tSec) || video.trimmed().isEmpty()) {
        showStatusMessage(QStringLiteral("无法识别跳转链接：%1").arg(url.left(80)), 5000);
        return;
    }
    QString path = video.trimmed();
    if (!QFileInfo::exists(path)) {
        // 只有文件名（Obsidian 卡片导出的链接就是文件名）：在课程列表与观看历史里找
        const QString want = QFileInfo(path).fileName();
        QStringList candidates = m_courseList->paths();
        for (const HistoryRecord &r : HistoryStore::instance().all())
            candidates << r.path;
        for (const QString &p : candidates) {
            if (QFileInfo(p).fileName().compare(want, Qt::CaseInsensitive) == 0
                && QFile::exists(p)) {
                path = p;
                break;
            }
        }
    }
    if (!QFileInfo::exists(path)) {
        showStatusMessage(QStringLiteral("未找到跳转目标视频：%1").arg(video), 6000);
        Logger::instance().warn(QStringLiteral("协议跳转未命中视频：%1").arg(video));
        return;
    }
    Logger::instance().info(QStringLiteral("协议跳转：%1 @ %2s")
                                .arg(QFileInfo(path).fileName())
                                .arg(tSec));
    // 跳转 = 打开该视频并定位到 t（带时间覆盖续播，不读观看历史进度）；
    // 先夹紧再乘，防超大 t 溢出（qint64 秒×1000）
    const qint64 tSecClamped = qBound<qint64>(qint64(0), tSec, qint64(86400000)); // 上限 1000 天
    openMediaPath(path, tSecClamped * 1000);
}

void MainWindow::handleClipJump(qint64 ms)
{
    if (!m_playerWidget->hasMedia())
        return;
    m_playerWidget->seekToMs(ms);
}

void MainWindow::onSceneClipCandidate(qint64 ms)
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty())
        return;
    // 与已有断点过近则忽略（防止同一切换多次触发）
    const QVector<Clip> existing = ClipStore::instance().clips(path);
    for (const Clip &c : existing) {
        if (qAbs(c.start - ms) < 2500)
            return;
    }
    Clip clip;
    clip.start = qMax<qint64>(0, ms);
    clip.end = 0;
    clip.type = Clip::Scene;
    clip.label = QStringLiteral("场景切换");
    ClipStore::instance().addClip(path, clip);
    Logger::instance().info(QStringLiteral("实时场景切换标签 @ %1").arg(clipHms(clip.start)));
}

void MainWindow::jumpToClip(bool next)
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty())
        return;
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    if (clips.isEmpty()) {
        showStatusMessage(QStringLiteral("当前视频没有标签"));
        return;
    }
    const qint64 pos = m_playerWidget->positionMs();
    if (next) {
        for (const Clip &c : clips) {
            if (c.start > pos + 300) {
                handleClipJump(c.start);
                return;
            }
        }
        showStatusMessage(QStringLiteral("已是最后一个标签"));
    } else {
        const Clip *target = nullptr;
        for (const Clip &c : clips) {
            if (c.start < pos - 300)
                target = &c;
        }
        if (target)
            handleClipJump(target->start);
        else
            showStatusMessage(QStringLiteral("已是第一个标签"));
    }
}

void MainWindow::applySubtitleSettings()
{
    m_playerWidget->setSubtitleFontFamily(AppSettings::subtitleFontFamily());
    m_playerWidget->setSubtitleTextColor(AppSettings::subtitleTextColor());
    m_playerWidget->setSubtitleFontSize(AppSettings::subtitleFontSize());
    m_playerWidget->setSubtitleOutline(AppSettings::subtitleOutline());
    m_playerWidget->setSubtitleBgOpacity(AppSettings::subtitleBgOpacity());
    m_playerWidget->setSubtitleBottomMargin(AppSettings::subtitleBottomMargin());
    m_playerWidget->setSubtitleWeight(AppSettings::subtitleWeight());
    m_playerWidget->setSubtitleHighlightColor(AppSettings::subtitleKeywordColor());
    // 手动断点颜色可能变化 → 同步重建进度条标记与断点面板（标记色=类型色，与面板重合）
    syncClipsFor(m_playerWidget->currentFilePath());
    // 播放类设置也在这里统一应用（启动与设置保存各调用一次）
    m_playerWidget->setSeekStepSeconds(AppSettings::seekStepSeconds());
}

// 画质增强参数/模式：启动与设置保存后各应用一次（工具栏总开关单独控制 on/off）。
// 智能模式下四段参数作为"手动干预" pins 推给 Agent（-1=该段自动）。
void MainWindow::applyEnhanceSettings()
{
    VideoFx::Options opt;
    opt.vivid.on = AppSettings::enhanceVividOn();
    opt.vivid.strength = AppSettings::enhanceVividStrength();
    opt.denoise.on = AppSettings::enhanceDenoiseOn();
    opt.denoise.strength = AppSettings::enhanceDenoiseStrength();
    opt.tone.on = AppSettings::enhanceToneOn();
    opt.tone.strength = AppSettings::enhanceToneStrength();
    opt.sharpen.on = AppSettings::enhanceSharpenOn();
    opt.sharpen.strength = AppSettings::enhanceSharpenStrength();
    m_enhanceAgentMode = AppSettings::enhanceMode() == QStringLiteral("agent");
    m_playerWidget->setEnhanceAgentMode(m_enhanceAgentMode);
    // 用户偏好样本：装载持久化历史并回存（微调生效时 Agent 内部会追加样本）
    {
        QSettings s;
        m_playerWidget->loadEnhancePreferenceJson(
            s.value(QStringLiteral("enhance/prefSamples")).toString());
    }
    m_playerWidget->setEnhanceSettings(opt);
    // 用户微调偏移：设置页保存时，把"被改过的段"的用户绝对值下发（0=强制关闭该段），
    // 未动过的段传 -1（Agent 保留原偏移/AI 继续管）。触摸标记由设置保存回调先行记录。
    if (m_pendingEnhanceOffsets) {
        m_pendingEnhanceOffsets = false;
        m_playerWidget->applyEnhanceUserOffsets(
            m_enhanceStageTouched[0] ? opt.vivid.on ? opt.vivid.strength : 0 : -1,
            m_enhanceStageTouched[1] ? opt.denoise.on ? opt.denoise.strength : 0 : -1,
            m_enhanceStageTouched[2] ? opt.tone.on ? opt.tone.strength : 0 : -1,
            m_enhanceStageTouched[3] ? opt.sharpen.on ? opt.sharpen.strength : 0 : -1);
        Logger::instance().info(QStringLiteral("画质微调下发：色彩%1 降噪%2 亮度%3 锐化%4（-1=未调，0=关）")
                                    .arg(m_enhanceStageTouched[0] ? QString::number(opt.vivid.on ? opt.vivid.strength : 0) : QStringLiteral("-1"),
                                         m_enhanceStageTouched[1] ? QString::number(opt.denoise.on ? opt.denoise.strength : 0) : QStringLiteral("-1"),
                                         m_enhanceStageTouched[2] ? QString::number(opt.tone.on ? opt.tone.strength : 0) : QStringLiteral("-1"),
                                         m_enhanceStageTouched[3] ? QString::number(opt.sharpen.on ? opt.sharpen.strength : 0) : QStringLiteral("-1")));
    }
    updateStatusBadge();
}

void MainWindow::syncSubtitlesFor(const QString &path)
{
    if (path.isEmpty())
        return;
    m_subCoord->ensureCachedSubtitles(path);
    m_subtitleEditor->setVideo(path);
    if (SubtitleStore::instance().hasCues(path))
        m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
    else
        m_playerWidget->clearSubtitles();
}

void MainWindow::onSubtitleToggleRequested(bool enabled)
{
    const QString path = m_playerWidget->currentFilePath();
    if (enabled) {
        if (path.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("请先打开一个视频再叠加字幕"), 4000);
            m_playerWidget->setSubtitleComboIndex(0);
            return;
        }
        m_playerWidget->setSubtitleEnabled(true);
        // 状态标记决定动作：已有识别完整的字幕→直接叠加；未识别完整→续接识别。
        // AI 校对不再自动补跑（手动入口：工具 → AI 优化字幕）。
        m_subCoord->ensureCachedSubtitles(path);
        const bool hasCues = SubtitleStore::instance().hasCues(path);
        const bool recognized = SubtitleStore::instance().isRecognized(path);
        const bool polished = SubtitleStore::instance().isPolished(path);
        if (hasCues)
            m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
        if (!hasCues || !recognized)
            startSubtitleGeneration(path);
        if (hasCues && recognized)
            statusBar()->showMessage(
                polished ? QStringLiteral("字幕已保存，直接调用")
                         : QStringLiteral("已加载字幕（尚未 AI 校对，可用「工具 → AI 优化字幕」）"),
                4000);
    } else {
        m_playerWidget->setSubtitleEnabled(false);
        m_liveSub->stop(); // 停止实时识别（已识别的字幕保留）
        statusBar()->showMessage(QStringLiteral("已关闭字幕叠加"), 3000);
    }
}

// 手动「翻译字幕」（双语）入口（工具菜单 / 字幕面板按钮 / 课程列表右键）。
// 一律入队 TaskOp::Translate（可反复重跑）；译文由任务收尾按条写回字幕存储，
// 完成后经 onBatchTaskCompleted 固化成稿并同步画面。设置→通用 可开「识别完成后自动翻译」。
void MainWindow::translateSubtitles(const QStringList &paths)
{
    if (!m_taskMgr) {
        statusBar()->showMessage(QStringLiteral("任务队列不可用"), 4000);
        return;
    }
    if (paths.isEmpty()) {
        statusBar()->showMessage(QStringLiteral("请先选择要翻译字幕的视频"), 4000);
        return;
    }
    if (!SubtitleTranslator::available()) {
        statusBar()->showMessage(
            QStringLiteral("翻译不可用：请先在 设置→在线 API 填入 API Key（GLM-4-Flash 免费注册即得）"),
            8000);
        return;
    }
    const int added = enqueueTasks(paths, TaskOp::Translate);
    if (added > 0)
        statusBar()->showMessage(
            QStringLiteral("已加入 %1 个翻译字幕任务（进度见底部任务队列）").arg(added), 5000);
    else
        statusBar()->showMessage(QStringLiteral("翻译任务已在队列中，等待执行"), 4000);
}

// 手动「AI 优化字幕」入口（工具菜单 / 课程列表右键）。
// 识别完成后不再自动校对，用户在这里显式触发：
//   · 当前播放视频 → 直接交给协调器（画面里可见“AI 优化字幕（n/N 块）”监视行）；
//   · 其他视频 → 入「优化字幕」任务队列（顺序执行、可取消）。
// 已完成过的字幕也允许重跑（TaskOp::Polish 可重复），便于改完文本再校对一遍。
void MainWindow::optimizeSubtitles(const QStringList &paths)
{
    if (!m_subCoord || !m_taskMgr) {
        statusBar()->showMessage(QStringLiteral("AI 优化暂不可用"), 4000);
        return;
    }
    if (paths.isEmpty()) {
        statusBar()->showMessage(QStringLiteral("请先选择要优化字幕的视频"), 4000);
        return;
    }
    if (!m_subCoord->polishUsable()) {
        showStatusMessage(
            QStringLiteral("AI 优化不可用：未配置在线 API Key（设置 → 在线 API，GLM-4-Flash 免费注册即得）"),
            8000);
        Logger::instance().warn(QStringLiteral("AI 优化：引擎未就绪（未配置在线 API Key）"));
        return;
    }

    const QString current = m_playerWidget->currentFilePath();
    QStringList queued;
    QStringList skipped;
    int direct = 0;
    for (const QString &path : paths) {
        if (path.isEmpty())
            continue;
        const QString name = QFileInfo(path).fileName();
        if (!m_courseList->hasPath(path)) {
            skipped << QStringLiteral("%1（不在课程列表）").arg(name);
            continue;
        }
        m_subCoord->ensureCachedSubtitles(path);
        if (!SubtitleStore::instance().hasCues(path)) {
            skipped << QStringLiteral("%1（还没有字幕）").arg(name);
            continue;
        }
        if (!SubtitleStore::instance().isRecognized(path)) {
            skipped << QStringLiteral("%1（字幕识别未完成）").arg(name);
            continue;
        }
        // 该视频已有校对在跑：不重复提交（当前片看监视行，队列片看任务行）
        const int lid = m_taskMgr->liveTaskId(path, TaskOp::Polish);
        const auto liveState = lid >= 0 ? m_taskMgr->stateOf(lid) : std::nullopt;
        if (liveState && *liveState == TaskState::Running) {
            skipped << QStringLiteral("%1（正在优化）").arg(name);
            continue;
        }
        bool pending = false;
        for (const TaskItem &t : m_taskMgr->tasks()) {
            if (t.path == path && t.op == TaskOp::Polish
                && (t.state == TaskState::Queued || t.state == TaskState::Running)) {
                pending = true;
                break;
            }
        }
        if (pending) {
            skipped << QStringLiteral("%1（优化任务已在队列）").arg(name);
            continue;
        }
        if (path == current) {
            m_subCoord->polishSubtitles(path); // 当前片直接跑，进度挂监视行
            ++direct;
        } else {
            queued << path;
        }
    }

    int added = 0;
    if (!queued.isEmpty()) {
        // 清掉旧的“优化完成”行，避免用户误以为这次没有执行
        for (const QString &p : queued)
            m_taskMgr->removeCompletedTasks(p, TaskOp::Polish);
        added = enqueueTasks(queued, TaskOp::Polish, QString(), true);
    }

    QString msg;
    if (direct > 0)
        msg = QStringLiteral("已开始 AI 优化当前视频字幕");
    if (added > 0)
        msg += QStringLiteral("%1已加入 %2 个视频的 AI 优化任务")
                   .arg(msg.isEmpty() ? QString() : QStringLiteral("；"))
                   .arg(added);
    if (!skipped.isEmpty())
        msg += QStringLiteral("%1未处理：%2")
                   .arg(msg.isEmpty() ? QString() : QStringLiteral("；"),
                        skipped.join(QStringLiteral("、")));
    if (msg.isEmpty())
        msg = QStringLiteral("没有可优化的字幕（请先生成字幕）");
    showStatusMessage(msg, 8000);
    Logger::instance().info(QStringLiteral("AI 优化字幕（手动）：%1").arg(msg));
}

void MainWindow::persistSubtitles(const QString &path)
{
    if (m_subCoord)
        m_subCoord->persistSubtitles(path);
}

void MainWindow::startSubtitleGeneration(const QString &path, bool quiet)
{
    if (m_subCoord)
        m_subCoord->startSubtitleGeneration(path, quiet);
}

// 移除课程 = 与这个视频有关的一切数据一并清除。
// 顺序：先脱离课程列表（此后 persist/polish 的归属守卫生效，迟到的完成事件写不回），
// 再停活动任务，再删各存储/磁盘缓存，最后清正在展示该视频的面板。
// 视频文件本身与用户其他数据不动；正在播放不强制停止。
void MainWindow::purgeVideoData(const QString &path)
{
    if (path.isEmpty())
        return;
    const QString name = QFileInfo(path).fileName();

    m_courseList->removePath(path); // 课程列表项本身

    // 双层架构：该视频的知识文档（总结/卡片/问答笔记…source_path=此视频）随课程
    // 移除一并清除（文献层全局解析页保留——文献是独立资产，见 PdfDocStore 语义）
    for (const KnowledgeDocument &d : DocumentStore::instance().allDocuments())
        if (d.sourcePath == path)
            DocumentStore::instance().removeDocument(d.id);

    // 实时识别（队列里未完成的实时行会随之移除）与队列任务：
    // 排队的直接移除；总结/AI 类运行中的会停掉对应 LLM 进程；
    // 批量字幕/断点运行中不可移除，其完成回调里的归属守卫会丢弃结果。
    if (m_taskMgr) {
        QList<int> ids;
        for (const TaskItem &t : m_taskMgr->tasks())
            if (t.path == path)
                ids << t.id;
        if (!ids.isEmpty())
            m_taskMgr->removeTasks(ids);
    }
    if (m_subCoord)
        m_subCoord->cancelPolishFor(path); // 丢弃该视频排队/在跑的 AI 校对块，并清校对计数残留

    // 各存储与磁盘缓存
    SubtitleStore::instance().removeCues(path);
    SubtitleCache::remove(path); // 字幕成稿缓存
    ClipStore::instance().clearClips(path);
    HistoryStore::instance().removeClips(path); // 断点标签 SQL 记录（未加载到内存时 clearClips 不会删）
    HistoryStore::instance().removeSummary(path); // 内容总结成稿 SQL 记录
    KnowledgeStore::instance().removeFor(path);   // 该视频抽出的知识点（跨视频检索索引）
    MindMapStore::instance().removeFor(path);     // 该视频的 AI 思维导图缓存
    DocAssetStore::instance().removeFor(path);    // 关键画面记录 + 自测题
    PdfDocStore::instance().removeForVideo(path); // 讲义关联+对齐（不再被引用的 PDF 解析页随之清除）
    ObsidianExport::purgeFiles(path); // 该视频导出到 Obsidian 的笔记与总览（须在删卡片前读导出清单）
    CardStore::instance().removeFor(path);        // 该视频的知识卡片+导出清单+OCR 缓存
    QDir(FrameGrabber::thumbDirFor(path)).removeRecursively(); // 断点帧缩略图缓存（磁盘）
    HistoryStore::instance().removeRecord(path); // 观看历史（续播位置/播放次数）
    AsrHelpers::removeCachedWav(path);           // 整片识别用的音频缓存
    m_playerWidget->removeDenoiseCopy(path);     // 音频降噪副本
    m_playerWidget->removeRemasterCopy(path);    // AI画质重制副本
    m_assistChain.remove(path); // 助手链式续跑（该视频不会有字幕完成事件了，防残留）

    // 最近播放菜单（QSettings 独立列表）
    if (m_recentPaths.removeAll(path) > 0) {
        QSettings settings;
        settings.setValue(QStringLiteral("recent/paths"), m_recentPaths);
        rebuildRecentMenu();
    }

    // 正在展示该视频的面板跟着清空（只清真的在显示它的：删视频 B 不得清掉
    // 正在看视频 A 的面板）
    if (m_subtitleEditor->videoPath() == path)
        m_subtitleEditor->setVideo(QString());

    // 当前正在播放该视频 → 清画面叠加
    if (path == m_playerWidget->currentFilePath()) {
        m_playerWidget->clearSubtitles();
        m_playerWidget->setClipMarkers({});
        m_playerWidget->setHandoutPageText(QString()); // 讲义页码浮层（关联已清）
        updateStatusBadge();
        refreshHandoutAlign(); // 对齐缓存随之清空（无关联 → 空表）
    }
    Logger::instance().info(QStringLiteral("已清理视频相关数据（字幕/断点/历史/缓存）：%1")
                                .arg(name));
}

// ---- 讲义/论文（PDF 解析入库 + 对齐 + 查看器 + 页码锚点闭环）----

// 「关联讲义/论文 PDF…」：选文件（可多选）→ 写关联 → 每份入队「解析 PDF」任务。
// 解析完成的进度/结果全在任务队列；讲义面板经 PdfDocStore 信号自动刷新。
void MainWindow::linkHandoutPdf(const QString &videoPath)
{
    if (videoPath.isEmpty())
        return;
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择讲义/论文 PDF"),
        QFileInfo(videoPath).absolutePath(),
        QStringLiteral("PDF 文件 (*.pdf);;所有文件 (*)"));
    if (files.isEmpty())
        return;
    int added = 0;
    for (const QString &pdf : files) {
        PdfDocStore::instance().link(videoPath, pdf);
        added += enqueueTasks({ videoPath }, TaskOp::ParsePdf, pdf, true,
                              QFileInfo(pdf).fileName());
    }
    showStatusMessage(added > 0
                          ? QStringLiteral("已关联 %1 份 PDF 并加入解析队列").arg(added)
                          : QStringLiteral("PDF 已关联（解析任务已在队列中或已完成）"),
                      6000);
    Logger::instance().info(QStringLiteral("关联讲义/论文：%1 ← %2 份 PDF")
                                .arg(QFileInfo(videoPath).fileName())
                                .arg(files.size()));
}

// 答疑成稿统一链接化：时间戳 + 讲义页码 [页 N]（候选表=当前播放视频关联的讲义）。
// 页码锚点实现收敛在 LlmUtils::linkifyPageRefs 一处；各成稿路径（回执/闲聊/答疑嵌帧）共用
QString MainWindow::linkifyAnswer(const QString &plain) const
{
    const QString video = m_playerWidget->currentFilePath();
    const QStringList docs =
        video.isEmpty() ? QStringList() : PdfDocStore::instance().pdfsForVideo(video);
    return AssistantDialog::linkifyAll(plain, docs);
}

// 页码锚点被点（docList=候选 PDF 表 '|' 分隔）：单份直接开；多份挑页 N 有文字的那份，
// 仍歧义则弹选择菜单。定位后把该 PDF 的对齐区间喂给查看器（回跳 chip 用）。
void MainWindow::openPdfPageAt(const QString &docList, int page)
{
    const QStringList docs = docList.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    if (docs.isEmpty() || page <= 0)
        return;
    QString target;
    QStringList existing;
    for (const QString &d : docs) {
        if (!QFileInfo::exists(d))
            continue;
        existing << d;
        if (target.isEmpty()) {
            for (const PdfPageText &p : PdfDocStore::instance().pagesFor(d)) {
                if (p.page == page && !p.text.trimmed().isEmpty()) {
                    target = d; // 页 N 有文字的那份优先（答案引用来源的可能性最大）
                    break;
                }
            }
        }
    }
    if (existing.isEmpty()) {
        showStatusMessage(QStringLiteral("PDF 文件已不存在（可能被移动/删除）"), 5000);
        return;
    }
    if (target.isEmpty())
        target = existing.first();
    if (existing.size() > 1 && !PdfDocStore::instance().pagesFor(target).isEmpty()) {
        // 页 N 有文字的唯一性检查：多份都存在时弹菜单让用户挑
        QStringList withPage;
        for (const QString &d : existing) {
            for (const PdfPageText &p : PdfDocStore::instance().pagesFor(d))
                if (p.page == page) {
                    withPage << d;
                    break;
                }
        }
        if (withPage.size() > 1) {
            QMenu menu(this);
            for (const QString &d : withPage)
                menu.addAction(QFileInfo(d).fileName())->setData(d);
            if (QAction *chosen = menu.exec(QCursor::pos()))
                target = chosen->data().toString();
        }
    }
    if (!m_pdfViewer)
        m_pdfViewer = new PdfViewerWindow; // 无 parent：任务栏独立按钮（同 AssistantDialog 约定）
    m_pdfViewer->setAttribute(Qt::WA_DeleteOnClose);
    if (!m_pdfViewer->property("zhi_wired").toBool()) {
        connect(m_pdfViewer, &PdfViewerWindow::seekRequested, this,
                [this](qint64 ms) { m_playerWidget->seekToMs(ms); });
        connect(m_pdfViewer, &QObject::destroyed, this, [this] { m_pdfViewer.clear(); });
        m_pdfViewer->setProperty("zhi_wired", true);
    }
    const QString video = m_playerWidget->currentFilePath();
    m_pdfViewer->setVideoContext(video, PdfDocStore::instance().alignFor(video, target));
    m_pdfViewer->openPdf(target, page);
}

// 当前视频的讲义对齐区间缓存重建（positionMsChanged 每 tick 查内存不查库）：
// 多份 PDF 的区间按关联顺序合并，页码浮层取第一份命中的页
void MainWindow::refreshHandoutAlign()
{
    m_activeAlign.clear();
    const QString video = m_playerWidget->currentFilePath();
    if (video.isEmpty())
        return;
    for (const QString &pdf : PdfDocStore::instance().pdfsForVideo(video)) {
        for (const PdfAlignRange &r : PdfDocStore::instance().alignFor(video, pdf)) {
            PdfAlignRange merged = r;
            // 多份 PDF 同一时刻命中时保持先关联者：跳过与前段重叠的区间
            if (!m_activeAlign.isEmpty()
                && r.startMs < m_activeAlign.last().endMs)
                continue;
            m_activeAlign.append(merged);
        }
    }
}

void MainWindow::handleCourseAction(const QString &path, const QString &op)
{
    if (op == QStringLiteral("play")) {
        openMediaPath(path);
    } else if (op == QStringLiteral("remove")) {
        const QString name = QFileInfo(path).fileName();
        // 移除会不可逆清除该视频全部衍生数据，必须让用户确认
        const auto ans = QMessageBox::question(
            this, QStringLiteral("移除课程"),
            QStringLiteral("将从课程列表移除「%1」，并清除其全部相关数据：\n"
                           "字幕成稿、标签、观看历史、最近播放及各类缓存。\n\n"
                           "该操作不可恢复，是否继续？")
                .arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes)
            return;
        purgeVideoData(path);
        Logger::instance().info(QStringLiteral("已从课程列表移除并清理全部相关数据：%1")
                                    .arg(name));
    } else if (op == QStringLiteral("removeMulti")) {
        const QStringList sel = m_courseList->selectedPaths();
        if (sel.isEmpty())
            return;
        const auto ans = QMessageBox::question(
            this, QStringLiteral("批量移除课程"),
            QStringLiteral("将移除所选 %1 个视频，并清除它们的全部相关数据\n"
                           "（字幕成稿、标签、观看历史及各类缓存）。\n\n"
                           "该操作不可恢复，是否继续？")
                .arg(sel.size()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes)
            return;
        for (const QString &p : sel)
            purgeVideoData(p);
        Logger::instance().info(QStringLiteral("已移除所选 %1 个文件").arg(sel.size()));
    } else if (op == QStringLiteral("batch")) {
        // 任务队列已建成（原「M6 接入」桩过期）：对所选课程入队「识别字幕 + 检测断点」
        const QStringList sel = m_courseList->selectedPaths();
        if (sel.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("请先在课程列表勾选要处理的视频"), 4000);
            return;
        }
        const int subAdded = enqueueTasks(sel, TaskOp::Subtitle, QString(), true);
        enqueueTasks(sel, TaskOp::Clip, QString(), true);
        statusBar()->showMessage(
            QStringLiteral("已为 %1 个视频加入字幕识别与标签检测任务").arg(subAdded), 6000);
    } else if (op == QStringLiteral("subtitle")) {
        startSubtitleGeneration(path);
    } else if (op == QStringLiteral("polish")) {
        optimizeSubtitles({path});
    } else if (op == QStringLiteral("polishMulti")) {
        const QStringList sel = m_courseList->selectedPaths();
        optimizeSubtitles(sel.isEmpty() ? QStringList{path} : sel);
    } else if (op == QStringLiteral("translate")) {
        translateSubtitles({path});
    } else if (op == QStringLiteral("translateMulti")) {
        const QStringList sel = m_courseList->selectedPaths();
        translateSubtitles(sel.isEmpty() ? QStringList{path} : sel);
    } else if (op == QStringLiteral("detect")) {
        runClipKeywords(path, QString());
    } else if (op == QStringLiteral("linkpdf")) {
        // 关联讲义/论文 PDF：选文件 → pdf_links 关联 → 入队解析（进度在任务队列）
        linkHandoutPdf(path);
    } else if (op == QStringLiteral("knowledge")) {
        enqueueKnowledge(path);
    } else if (op == QStringLiteral("cards")) {
        enqueueCards(path);
    } else if (op == QStringLiteral("mindmapMulti")) {
        // 批量生成思维导图：入口侧按任务材料守卫同口径预筛（总结/知识点/带标签断点
        // 全空的视频跳过并说明，避免入队即失败）；MindMap 可重跑、不参与播放互斥
        const QStringList sel = m_courseList->selectedPaths();
        QStringList targets;
        QStringList skipped;
        for (const QString &p : sel) {
            QString summary;
            qint64 size = 0, mtime = 0;
            const bool hasSummary =
                HistoryStore::instance().summaryTextFor(p, &summary, &size, &mtime)
                && !summary.trimmed().isEmpty();
            bool hasMaterial = hasSummary || KnowledgeStore::instance().countFor(p) > 0;
            if (!hasMaterial) {
                ClipStore::instance().loadClips(p);
                for (const Clip &c : ClipStore::instance().clips(p)) {
                    if (!c.label.trimmed().isEmpty()) {
                        hasMaterial = true;
                        break;
                    }
                }
            }
            if (hasMaterial)
                targets << p;
            else
                skipped << p;
        }
        if (targets.isEmpty()) {
            showStatusMessage(QStringLiteral("所选视频都没有可用材料（内容总结/知识点/标签），"
                                            "请先在知识中心生成内容总结"),
                              6000);
            return;
        }
        const int added = enqueueTasks(targets, TaskOp::MindMap, QString(), true);
        QString msg = QStringLiteral("已为 %1 个视频加入思维导图生成任务").arg(added);
        if (!skipped.isEmpty())
            msg += QStringLiteral("；%1 个视频没有可用材料已跳过").arg(skipped.size());
        showStatusMessage(msg, 6000);
    } else if (op == QStringLiteral("enhance")) {
        if (auto *act = action(QStringLiteral("toggle.enhance")))
            act->setChecked(true);
        showStatusMessage(QStringLiteral("已开启画质增强（作用于当前播放画面）"), 4000);
        Logger::instance().info(QStringLiteral("课程操作[enhance] 开启实时画质增强：%1")
                                    .arg(QFileInfo(path).fileName()));
    } else if (op == QStringLiteral("remaster")) {
        // AI画质副本：按设置页「画质」区的管线配置生成重制副本（真链增强+时域，
        // 可选超分/插帧），完成后开启「画质增强」即可自动播放重制版
        QStringList sel = m_courseList->selectedPaths();
        if (sel.isEmpty())
            sel << path; // 右键单项且不在选区：处理被点中的那个
        const int n = enqueueTasks(sel, TaskOp::Remaster,
                                   action(QStringLiteral("toggle.denoise"))->isChecked()
                                       ? QStringLiteral("denoise")
                                       : QString());
        showStatusMessage(QStringLiteral("已加入 %1 个AI画质副本生成任务（进度见任务队列）").arg(n),
                          5000);
    } else {
        Logger::instance().info(QStringLiteral("未识别的课程操作[%1]：%2").arg(op, path));
    }
}

void MainWindow::addToRecentList(const QString &path)
{
    m_recentPaths.removeAll(path);
    m_recentPaths.prepend(path);
    while (m_recentPaths.size() > 5)
        m_recentPaths.removeLast();
    QSettings settings;
    settings.setValue(QStringLiteral("recent/paths"), m_recentPaths);
    rebuildRecentMenu();
}

void MainWindow::rebuildRecentMenu()
{
    QSettings settings;
    m_recentPaths = settings.value(QStringLiteral("recent/paths")).toStringList();
    m_recentPaths.removeAll(QString());
    if (!m_recentMenu)
        return;
    m_recentMenu->clear();
    if (m_recentPaths.isEmpty()) {
        auto *empty = m_recentMenu->addAction(QStringLiteral("（暂无最近播放）"));
        empty->setEnabled(false);
        return;
    }
    for (const QString &path : m_recentPaths) {
        auto *a = m_recentMenu->addAction(QFileInfo(path).fileName());
        a->setData(path);
        a->setToolTip(path);
        connect(a, &QAction::triggered, this, [this, path]() { openMediaPath(path); });
    }
}

// ==================== AI 助手（对话式知识功能统一入口） ====================
// 用户在左栏用一句话表达需求 → KnowledgeAgent 解析成指令（云端 JSON，离线规则兜底）
// → 按指令分发到任务队列/QaAgent/播放器。右侧是知识五视图（取代原独立知识中心窗），
// 生成结果仍落在各视图页（对话只做发起与回执），助手可代理切页。

void MainWindow::openAssistant()
{
    if (!m_assistant) {
        // 提问+知识合并单窗：构造后立即把知识库挂进右侧（双层架构：助手右侧=知识库
        // 文档列表+阅读）。无 parent：任务栏独立显示、最小化进任务栏，可与主窗口并行。
        m_assistant = new AssistantDialog;
        connect(this, &QObject::destroyed, m_assistant, &QObject::deleteLater);
        m_assistLibrary = new KnowledgeLibraryWidget;
        m_assistant->attachKnowledge(m_assistLibrary);
        wireKnowledgeLibrary(m_assistLibrary);
        connect(m_assistant, &AssistantDialog::userSubmitted, this,
                &MainWindow::handleAssistantUtterance);
        connect(m_assistant, &AssistantDialog::seekRequested, this,
                [this](qint64 ms) { m_playerWidget->seekToMs(ms); });
        // 讲义页码锚点被点 → 打开/复用 PDF 查看器定位该页（多份关联时内部消歧）
        connect(m_assistant, &AssistantDialog::openPdfPageRequested, this,
                &MainWindow::openPdfPageAt);
        // 文献「📥 入库」链接被点 → 下载 PDF 挂讲义并入队解析（闭环见 ensureLitFinder）
        connect(m_assistant, &AssistantDialog::downloadPaperRequested, this,
                &MainWindow::handlePaperDownload);
        // 助手专用答疑器：与卡片面板的 m_qaAgent 分开（各自的流式/成卡互不串扰），
        // 答案照常落成答疑卡入 CardStore（与面板答疑同库同权）
        m_assistQa = new QaAgent(this);
        connect(m_assistQa, &QaAgent::stateChanged, this, [this](const QString &info) {
            if (m_assistant)
                m_assistant->setBusy(true, info);
        });
        connect(m_assistQa, &QaAgent::partial, this,
                [this](const QString &, const QString &soFar) {
                    if (m_assistant)
                        m_assistant->appendAgentDelta(soFar);
                });
        connect(m_assistQa, &QaAgent::finished, this,
                [this](const QString &p, const QString &question, const QString &answer) {
                    writeQaCard(p, question, answer, m_assistAskedMs);
                    Logger::instance().info(QStringLiteral("AI 助手答疑完成：%1 — %2")
                                                .arg(QFileInfo(p).fileName(), question.left(30)));
                    // 成稿收尾走"引用就地嵌帧"：提炼类回答每条 [时间] 下方直接配对应画面
                    if (m_assistant)
                        finishQaAnswerWithFrames(p, answer);
                });
        connect(m_assistQa, &QaAgent::failed, this, [this](const QString &, const QString &reason) {
            Logger::instance().warn(QStringLiteral("AI 助手答疑失败：%1").arg(reason));
            if (m_assistant) {
                m_assistant->finishAgentMessage(false, reason.toHtmlEscaped());
                m_assistant->setBusy(false, QString());
            }
        });
        // 「停止」：中止在途请求（意图解析/答疑/闲聊流式/文献检索），代次守卫丢弃迟到回调
        connect(m_assistant, &AssistantDialog::stopRequested, this, [this] {
            ++m_assistChatGen;
            ++m_assistFrameGen; // 在途画面截取一并作废
            if (m_assistChatReply) {
                LlmUtils::cancelReply(m_assistChatReply);
                m_assistChatReply = nullptr;
            }
            if (m_litChatReply) { // 文献点评/对比的在途流式一并中止
                LlmUtils::cancelReply(m_litChatReply);
                m_litChatReply = nullptr;
            }
            if (m_agent && m_agent->busy())
                m_agent->cancel();
            if (m_assistQa && m_assistQa->busy())
                m_assistQa->stop();
            if (m_litFinder && m_litFinder->busy())
                m_litFinder->stop(); // 迟到的检索/对比回调随代次作废
            m_assistant->setBusy(false, QString());
            m_assistant->finishStopped(); // 关闭流式气泡（防 ▌ 残留）+ 系统提示
        });
        // 「新对话」：清消息流 + 重置意图引擎的对话历史（指代消解从零开始）
        connect(m_assistant, &AssistantDialog::newChatRequested, this, [this] {
            ++m_assistChatGen;
            ++m_assistFrameGen; // 在途画面截取一并作废：别把旧对话的帧补进新会话
            if (m_assistChatReply) {
                LlmUtils::cancelReply(m_assistChatReply);
                m_assistChatReply = nullptr;
            }
            if (m_agent && m_agent->busy())
                m_agent->cancel();
            if (m_assistQa && m_assistQa->busy())
                m_assistQa->stop();
            if (m_litFinder && m_litFinder->busy())
                m_litFinder->stop(); // 旧对话的文献检索/下载一并作废（结果别插进新会话）
            if (m_agent)
                m_agent->resetHistory();
            m_assistant->clearConversation();
            Logger::instance().info(QStringLiteral("AI 助手：已开始新对话"));
        });
        updateAssistantVideoHeader();
        Logger::instance().info(QStringLiteral("AI 助手窗口已打开（含知识五视图）"));
    }
    refreshKnowledgeMap(); // 打开即铺最新聚合（原知识中心窗的打开时刷新语义保留）
    m_assistant->show();
    m_assistant->raise();
    m_assistant->activateWindow();
}

void MainWindow::handleAssistantUtterance(const QString &text)
{
    if (text.trimmed().isEmpty() || !m_assistant)
        return;
    if (!m_agent) {
        m_agent = new KnowledgeAgent(this);
        connect(m_agent, &KnowledgeAgent::resolved, this,
                &MainWindow::dispatchAssistantCommand);
        // 意图解析云端失败如实报错（2026-11-15 定案：agent 不考虑断网使用，不再回退本地规则）
        connect(m_agent, &KnowledgeAgent::failed, this, [this](const QString &reason) {
            if (!m_assistant)
                return;
            m_assistant->finishAgentMessage(
                false, QStringLiteral("AI 助手当前不可用：%1").arg(reason.toHtmlEscaped()));
            m_assistant->setBusy(false, QString());
        });
    }
    // 新一轮提问：作废在途的闲聊流式与意图解析（迟到回调经代次校验丢弃）
    ++m_assistChatGen;
    if (m_assistChatReply) {
        LlmUtils::cancelReply(m_assistChatReply);
        m_assistChatReply = nullptr;
    }
    if (m_agent->busy())
        m_agent->cancel();
    m_assistLastUtterance = text.trimmed();
    m_assistant->setBusy(true, QStringLiteral("正在理解你的需求…"));
    m_agent->resolveAsync(collectAgentContext(), m_assistLastUtterance);
}

AgentContext MainWindow::collectAgentContext() const
{
    AgentContext c;
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty())
        return c;
    c.videoName = QFileInfo(path).fileName();
    c.durationMs = m_playerWidget->durationMs();
    c.positionMs = m_playerWidget->positionMs();
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    c.cueCount = cues.size();
    c.subtitlesComplete = SubtitleStore::instance().isComplete(path);
    QString sum;
    c.hasSummary = HistoryStore::instance().summaryTextFor(path, &sum, nullptr, nullptr)
                   && !sum.trimmed().isEmpty();
    c.clipCount = ClipStore::instance().clips(path).size();
    c.literatureCount = PdfDocStore::instance().pdfsForVideo(path).size();
    c.hasKnowledgeDoc = !DocumentStore::instance()
                             .documentsByType(QStringLiteral("video_notes"))
                             .isEmpty();
    // 双层上下文：活动层 + 文献层当前打开文献（Agent 取材路由的硬约束）
    c.activeLayer = (m_layerStack && m_layerStack->currentIndex() == 1)
                        ? QStringLiteral("literature")
                        : QStringLiteral("video");
    c.openPaperPath = m_paperLibrary ? m_paperLibrary->openPdfPath() : QString();
    c.openPaperPage = m_paperLibrary ? m_paperLibrary->currentPage() : 0;
    return c;
}

void MainWindow::updateAssistantVideoHeader()
{
    if (!m_assistant)
        return;
    const AgentContext c = collectAgentContext();
    if (c.videoName.isEmpty()) {
        m_assistant->setVideoInfo(QStringLiteral("未打开视频——打开后我可以帮你处理它"));
        return;
    }
    const QString sub = c.cueCount <= 0 ? QStringLiteral("无字幕")
                        : c.subtitlesComplete ? QStringLiteral("字幕已保存")
                                              : QStringLiteral("字幕识别未完整");
    m_assistant->setVideoInfo(
        QStringLiteral("当前视频：%1 · 时长 %2 · %3 · 标签 %4 · 文献 %5%6%7")
            .arg(c.videoName.toHtmlEscaped(), clipHms(c.durationMs), sub,
                 QString::number(c.clipCount), QString::number(c.literatureCount),
                 c.hasSummary ? QStringLiteral(" · 有总结") : QString(),
                 c.hasKnowledgeDoc ? QStringLiteral(" · 有知识文档") : QString()));
}

// 队列任务完成 → 对话窗系统消息。针对知识类+字幕任务（降噪/断点等
// 与对话上下文无关的类型不刷屏）；窗口未创建则什么都不做。
void MainWindow::assistantTaskNote(const QString &path, TaskOp op, bool ok, const QString &message)
{
    if (!m_assistant)
        return;
    QString text;
    switch (op) {
    case TaskOp::Summary:
        text = ok ? QStringLiteral("内容总结已完成，知识文档已更新。")
                  : QStringLiteral("内容总结失败：") + message;
        break;
    case TaskOp::Knowledge:
        text = ok ? QStringLiteral("知识点抽取完成，知识文档已更新。")
                  : QStringLiteral("知识点抽取失败：") + message;
        break;
    case TaskOp::Cards:
        text = ok ? QStringLiteral("知识卡片已生成，知识文档已更新。")
                  : QStringLiteral("知识卡片生成失败：") + message;
        break;
    case TaskOp::MindMap:
        text = ok ? QStringLiteral("思维导图已生成，知识文档已更新。")
                  : QStringLiteral("思维导图生成失败：") + message;
        break;
    case TaskOp::Keyframes:
        text = ok ? QStringLiteral("关键画面已挑选，知识文档已更新。")
                  : QStringLiteral("关键画面挑选失败：") + message;
        break;
    case TaskOp::Quiz:
        text = ok ? QStringLiteral("自测题已生成，在知识文档「自测题」节（导出后答案可折叠）。")
                  : QStringLiteral("自测题生成失败：") + message;
        break;
    case TaskOp::AiClip:
        text = ok ? QStringLiteral("AI 自动标签已生成，见进度条标记与知识文档。")
                  : QStringLiteral("AI 自动标签失败：") + message;
        break;
    case TaskOp::Subtitle:
        text = ok ? QStringLiteral("字幕识别完成。") : QStringLiteral("字幕识别失败：") + message;
        break;
    default:
        return;
    }
    m_assistant->appendSystemMessage(
        QStringLiteral("%1<b>%2</b>（%3）")
            .arg(ok ? QStringLiteral("✓ ") : QStringLiteral("✗ "), text.toHtmlEscaped(),
                 QFileInfo(path).fileName().toHtmlEscaped()));
    updateAssistantVideoHeader();
}

void MainWindow::writeQaCard(const QString &path, const QString &question, const QString &answer,
                             qint64 startMs)
{
    Q_UNUSED(startMs);
    // 双层架构：答疑成稿落「问答笔记」文档（追加式聚合，一篇/视频）——原 Qa 卡废止
    if (!m_courseList->hasPath(path)) {
        Logger::instance().info(QStringLiteral("答疑记录跳过：视频已不在课程列表：%1")
                                    .arg(QFileInfo(path).fileName()));
        return;
    }
    const QString title = QStringLiteral("《%1》· 问答笔记").arg(QFileInfo(path).fileName());
    // 追加：读旧正文拼新节（同键 upsert 会整篇替换，这里需要累积语义）
    QString old;
    for (const KnowledgeDocument &d : DocumentStore::instance().documentsByType(
             QStringLiteral("qa_note"))) {
        if (d.sourcePath == path) {
            old = d.bodyMd;
            break;
        }
    }
    const QString section = QStringLiteral("### %1\n\n%2\n\n").arg(question, answer.trimmed());
    if (DocumentStore::instance()
            .upsertDocument(title, QStringLiteral("qa_note"), path,
                            old.isEmpty()
                                ? QStringLiteral("## 问答记录\n\n") + section
                                : old + section,
                            QStringLiteral("{}"))
        <= 0)
        Logger::instance().warn(QStringLiteral("问答笔记写入失败"));
}

// 文献检索/对比成稿入知识库（双层架构）：literature/comparison 文档，正文=LLM 成稿
//（含对比表 Markdown，知识库渲染端同源支持）。无当前视频（或已移除课程）时跳过：
// 文献文档按视频归档（source_path），无挂靠点会在列表里无处安放
void MainWindow::writeLiteratureCard(const QString &question, const QString &answer)
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty() || !m_courseList->hasPath(path)) {
        Logger::instance().info(QStringLiteral("文献文档跳过：无课程视频挂靠（结果仅在对话中）"));
        return;
    }
    if (DocumentStore::instance()
            .upsertDocument(question.left(80), QStringLiteral("literature"), path, answer,
                            QStringLiteral("{}"))
        <= 0)
        Logger::instance().warn(QStringLiteral("文献文档写入失败"));
    else
        Logger::instance().info(QStringLiteral("文献文档已入知识库：%1").arg(question.left(30)));
}

// 层切换（类 Web）：栈页 + 切换钮 + 工具栏整体替换 + 联动上下文刷新。
// buildToolBar 在本函数之后执行——工具栏判空防御首次调用。
void MainWindow::switchWorkLayer(bool literature)
{
    if (m_layerStack)
        m_layerStack->setCurrentIndex(literature ? 1 : 0);
    // 行首层选择器两对同步高亮（程序 setChecked 不触发 clicked，无回环）
    for (const auto &pair : m_layerSwitchPairs) {
        if (pair.first)
            pair.first->setChecked(!literature);
        if (pair.second)
            pair.second->setChecked(literature);
    }
    // 工具栏整体替换（QMainWindow 布局自动回收隐藏栏的空间）
    if (m_videoToolBar)
        m_videoToolBar->setVisible(!literature);
    if (m_litToolBar)
        m_litToolBar->setVisible(literature);
    // 右栏弹出条只属于视频层；文献层全宽使用
    if (m_panelToggle)
        m_panelToggle->setVisible(!literature);
    if (literature && m_paperLibrary) {
        // 联动上下文：当前视频 + 内嵌阅读器打开文献的对齐区间（chip 回跳）
        const QString video = m_playerWidget->currentFilePath();
        const QString pdf = m_paperLibrary->openPdfPath();
        m_paperLibrary->setAlignContext(video, pdf,
                                        pdf.isEmpty()
                                            ? QVector<PdfAlignRange>()
                                            : PdfDocStore::instance().alignFor(video, pdf));
    }
}

// ---- 知识库（📚）：文档列表+阅读（跨层锚点），独立窗与助手右侧两实例并存 ----

// 库实例信号统一接线：seek / zhiying:// / 文献页码 / 再生成编排
void MainWindow::wireKnowledgeLibrary(KnowledgeLibraryWidget *w)
{
    connect(w, &KnowledgeLibraryWidget::seekRequested, this,
            [this](qint64 ms) { m_playerWidget->seekToMs(ms); });
    connect(w, &KnowledgeLibraryWidget::openJumpUrlRequested, this,
            [this](const QString &url) { openJumpUrl(url); });
    connect(w, &KnowledgeLibraryWidget::openPdfPageRequested, this,
            [this](const QString &pdfPath, int page) { openPdfPageAt(pdfPath, page); });
    connect(w, &KnowledgeLibraryWidget::regenerateRequested, this,
            &MainWindow::handleLibraryRegenerate);
}

void MainWindow::openKnowledgeLibrary()
{
    if (!m_libraryWindow) {
        m_libraryWindow = new QDialog(this, Qt::Window);
        m_libraryWindow->setWindowTitle(QStringLiteral("知识库"));
        m_libraryWindow->resize(960, 640);
        m_libraryWinPanel = new KnowledgeLibraryWidget(m_libraryWindow);
        auto *lay = new QVBoxLayout(m_libraryWindow);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->addWidget(m_libraryWinPanel);
        wireKnowledgeLibrary(m_libraryWinPanel);
        const QByteArray geo = QSettings().value(QStringLiteral("knowledgeLibrary/geometry")).toByteArray();
        if (!geo.isEmpty())
            m_libraryWindow->restoreGeometry(geo);
        connect(m_libraryWindow, &QDialog::finished, this, [this](int) {
            QSettings().setValue(QStringLiteral("knowledgeLibrary/geometry"),
                                 m_libraryWindow->saveGeometry());
        });
    }
    m_libraryWindow->show();
    m_libraryWindow->raise();
    m_libraryWindow->activateWindow();
}

// 知识库「再生成」：按文档类型映射回对应任务（队列可取消；文档刷新由任务完成回调统一做）
void MainWindow::handleLibraryRegenerate(const QString &type, const QString &sourcePath)
{
    if (sourcePath.isEmpty()) {
        showStatusMessage(QStringLiteral("该文档无来源挂靠，无法再生成"), 5000);
        return;
    }
    if (!m_courseList->hasPath(sourcePath)) {
        showStatusMessage(QStringLiteral("来源视频已不在课程列表，无法再生成"), 5000);
        return;
    }
    bool known = true;
    TaskOp op = TaskOp::Summary;
    if (type == QLatin1String("summary"))
        op = TaskOp::Summary;
    else if (type == QLatin1String("quiz"))
        op = TaskOp::Quiz;
    else if (type == QLatin1String("mindmap"))
        op = TaskOp::MindMap;
    else if (type == QLatin1String("keyframes"))
        op = TaskOp::Keyframes;
    else if (type == QLatin1String("card"))
        op = TaskOp::Cards;
    else if (type == QLatin1String("point_index"))
        op = TaskOp::Knowledge;
    else
        known = false;
    if (!known) {
        showStatusMessage(QStringLiteral("该类型文档由对话生成，请重新向助手提问"), 5000);
        return;
    }
    enqueueTasks({ sourcePath }, op);
}

QString MainWindow::assistantCapabilityHtml() const
{
    QString html = QStringLiteral(
        "我是你的 AI 知识助手——我的能力就是你的「手」，直接说话即可：<br>"
        "· <b>生成文档</b>：内容总结 / 知识卡片 / 知识点 / 思维导图 / 自测题 / 关键画面"
        "（全部自动存入知识库）<br>"
        "· <b>答疑与检索</b>：就视频与文献内容提问（带可点击时间/页码引用）、搜索字幕、跳转播放<br>"
        "· <b>字幕操作</b>：「生成字幕」「把字幕翻译成英文（双语）」「搜一下 二叉树」<br>"
        "· <b>播放器操作</b>：「打开/关闭降噪」「打开画质增强」「导出视频」「添加标签（可带说明）」"
        "「检测标签（可给关键词）」<br>"
        "· <b>文献</b>：联网查文献、对比论文、绘图（「把 Table 2 画成柱状图」）、多篇综述、"
        "添加文献 PDF、速读/翻译/深读<br>"
        "· <b>导航</b>：「打开 xx 那个视频」「打开知识库/思维导图」<br>");
    if (aiClipAvailable())
        html += QStringLiteral("<br><br>试试直接说，例如：「帮我生成这节课的复习导图」");
    else
        html += QStringLiteral(
            "<br><br>生成/答疑/翻译/绘图类功能需要在线 API Key（设置 → 在线 API，"
            "GLM-4-Flash-250414 免费注册即得）；开关/跳转/搜索/打开知识库等指令无需 Key。");
    return html;
}

// 指令分发：把解析出的 AgentCommand 落到既有管线。生成类=任务队列（含缺字幕的
// 链式识别），答疑=QaAgent 流式，搜索/跳转=就地执行，闲聊=在线流式作答。
void MainWindow::dispatchAssistantCommand(const AgentCommand &cmd)
{
    if (!m_assistant)
        return;
    const QString action = cmd.action;
    const auto reply = [this, &cmd](const QString &fallback) {
        // 优先用模型给的回执；纯文本统一链接化（时间戳 + 讲义页码）
        m_assistant->finishAgentMessage(true, cmd.reply.isEmpty() ? fallback : linkifyAnswer(cmd.reply));
        m_assistant->setBusy(false, QString());
    };
    const auto fail = [this](const QString &msg) {
        m_assistant->finishAgentMessage(false, msg);
        m_assistant->setBusy(false, QString());
    };

    if (agentActionNeedsVideo(action) && m_playerWidget->currentFilePath().isEmpty()) {
        reply(QStringLiteral("请先打开一个视频，我才能帮你处理它。"));
        return;
    }
    const QString path = m_playerWidget->currentFilePath();

    // ---- 就地执行类 ----
    if (action == QLatin1String("seek")) {
        // 相对进退/开头结尾/绝对时刻的区分全在 planSeek（纯函数，自测覆盖）；
        // "快进10秒"是从当前位置前进 10 秒，不是旧实现的"跳到 0:10"
        const AgentRules::SeekPlan plan =
            AgentRules::planSeek(m_assistLastUtterance, cmd.timeText,
                                 m_playerWidget->positionMs(), m_playerWidget->durationMs(),
                                 AppSettings::seekStepSeconds());
        switch (plan.kind) {
        case AgentRules::SeekPlan::Relative:
            m_playerWidget->seekToMs(plan.ms);
            reply(QStringLiteral("已%1 %2 秒，当前 %3。")
                      .arg(plan.delta > 0 ? QStringLiteral("快进") : QStringLiteral("倒退"),
                           QString::number(qAbs(plan.delta) / 1000), clipHms(plan.ms)));
            return;
        case AgentRules::SeekPlan::Head:
            m_playerWidget->seekToMs(0);
            reply(QStringLiteral("已回到开头。"));
            return;
        case AgentRules::SeekPlan::Tail:
            m_playerWidget->seekToMs(plan.ms);
            reply(QStringLiteral("已跳到结尾附近（%1）。").arg(clipHms(plan.ms)));
            return;
        case AgentRules::SeekPlan::Absolute:
            m_playerWidget->seekToMs(plan.ms);
            reply(QStringLiteral("已跳转到 %1。").arg(clipHms(plan.ms)));
            return;
        case AgentRules::SeekPlan::Invalid:
        default:
            reply(QStringLiteral("请告诉我具体时间，例如：「跳到 12:30」「快进 1 分钟」「回到开头」。"));
            return;
        }
    }
    if (action == QLatin1String("search")) {
        const QString kw = cmd.keyword.isEmpty() ? m_assistLastUtterance : cmd.keyword;
        if (kw.trimmed().isEmpty()) {
            reply(QStringLiteral("请告诉我要搜索的词，例如：「搜一下 二叉树」。"));
            return;
        }
        const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
        const auto hitLine = [](const Subtitle::Cue &c) {
            return QStringLiteral("<a href=\"#t=%1\">[%2]</a> %3")
                .arg(QString::number(c.start / 1000.0, 'f', 1), clipHms(c.start),
                     c.text.toHtmlEscaped());
        };
        QStringList lines;
        int total = 0;
        for (const Subtitle::Cue &c : cues) {
            if (!c.text.contains(kw, Qt::CaseInsensitive))
                continue;
            ++total;
            if (lines.size() < 15)
                lines << hitLine(c);
        }
        // 字面整词无命中 → 按词回退再搜：字幕是口语文本，"栈的应用"几乎不会
        // 连写出现，拆成"栈/应用"分开搜才找得到（内容存在却报"没有找到"是
        // 搜索的主诉）。每组词限 5 条、最多 6 组，控住回执长度。
        QStringList wordLines;
        if (lines.isEmpty()) {
            const QStringList words = QaTerms::splitSearchTerms(kw);
            for (const QString &w : words) {
                if (w == kw) // 与整词相同的词不必重搜
                    continue;
                int hits = 0;
                QStringList group;
                for (const Subtitle::Cue &c : cues) {
                    if (!c.text.contains(w, Qt::CaseInsensitive))
                        continue;
                    ++hits;
                    if (group.size() < 5)
                        group << hitLine(c);
                }
                if (hits > 0)
                    wordLines << QStringLiteral("<b>「%1」</b>（%2 处）：%3")
                                  .arg(w.toHtmlEscaped(), QString::number(hits),
                                       group.join(QStringLiteral("；")));
                if (wordLines.size() >= 6)
                    break;
            }
        }
        if (lines.isEmpty() && wordLines.isEmpty()) {
            reply(QStringLiteral("字幕里没有找到关于「%1」的内容。").arg(kw.toHtmlEscaped()));
            return;
        }
        if (!lines.isEmpty()) {
            QString html = QStringLiteral("字幕里找到 <b>%1</b> 处「%2」：<br>%3")
                               .arg(QString::number(total), kw.toHtmlEscaped(),
                                    lines.join(QStringLiteral("<br>")));
            if (total > lines.size())
                html += QStringLiteral("<br>…（仅列出前 %1 处）").arg(lines.size());
            reply(html);
            return;
        }
        reply(QStringLiteral("字幕里没有整句包含「%1」，按词找到这些（点击时间跳转）：<br>%2")
                  .arg(kw.toHtmlEscaped(), wordLines.join(QStringLiteral("<br>"))));
        return;
    }
    if (action == QLatin1String("find_papers")) {
        dispatchFindPapers(cmd);
        return;
    }
    if (action == QLatin1String("compare_papers")) {
        dispatchComparePapers(cmd);
        return;
    }
    if (action == QLatin1String("paper_summarize")) {
        dispatchPaperSummarize();
        return;
    }
    if (action == QLatin1String("paper_translate")) {
        dispatchPaperTranslate();
        return;
    }
    if (action == QLatin1String("paper_plot")) {
        // 需求原话双源：本地规则放 keyword；云端意图放 params.requirement
        QString requirement = cmd.keyword;
        if (requirement.trimmed().isEmpty())
            requirement = cmd.params.value(QStringLiteral("requirement")).toString();
        dispatchPaperPlot(requirement);
        return;
    }
    // ---- "agent 的手"（2026-11-15 按钮能力对话化）----
    if (action == QLatin1String("translate_subtitles")) {
        const QString path = m_playerWidget->currentFilePath();
        if (SubtitleStore::instance().cues(path).isEmpty()) {
            reply(QStringLiteral("这个视频还没有字幕，先说「生成字幕」，识别完成后我再翻译。"));
            return;
        }
        if (!SubtitleTranslator::available()) {
            reply(QStringLiteral("翻译不可用：请先在 设置 → 在线 API 填入 API Key。"));
            return;
        }
        translateSubtitles({ path });
        reply(QStringLiteral("已加入「翻译字幕」任务（目标语言取 设置 → 通用），"
                            "完成后播放时原声+译文双行显示。"));
        return;
    }
    if (action == QLatin1String("toggle_denoise") || action == QLatin1String("toggle_enhance")) {
        // 注意：局部 action(=cmd.action) 遮蔽成员函数，经 this-> 取注册动作
        QAction *act =
            this->action(action == QLatin1String("toggle_denoise")
                             ? QStringLiteral("toggle.denoise")
                             : QStringLiteral("toggle.enhance"));
        const QString want = cmd.view.isEmpty() ? cmd.params.value("on").toString() : cmd.view;
        if (want == QStringLiteral("on") || want == QStringLiteral("true"))
            act->setChecked(true);
        else if (want == QStringLiteral("off") || want == QStringLiteral("false"))
            act->setChecked(false);
        else
            act->setChecked(!act->isChecked()); // 未指明 → 切换
        reply(QStringLiteral("%1已%2。")
                  .arg(action == QLatin1String("toggle_denoise") ? QStringLiteral("音频降噪")
                                                                 : QStringLiteral("画质增强"),
                       act->isChecked() ? QStringLiteral("开启") : QStringLiteral("关闭")));
        return;
    }
    if (action == QLatin1String("export_video")) {
        if (m_playerWidget->currentFilePath().isEmpty()) {
            reply(QStringLiteral("请先打开一个视频再导出。"));
            return;
        }
        this->action(QStringLiteral("file.export"))->trigger(); // 导出对话框（选项在框内确认）
        reply(QStringLiteral("已打开导出对话框：烧录字幕/降噪/画质等选项在框内确认后开始。"));
        return;
    }
    if (action == QLatin1String("add_clip")) {
        addManualClip(); // 当前播放时刻手动断点（B 键等效）
        const QString note = cmd.guidance.isEmpty()
                                 ? cmd.params.value(QStringLiteral("note")).toString()
                                 : cmd.guidance;
        reply(note.isEmpty() ? QStringLiteral("已在当前播放时刻添加标签，进度条上出现标记。")
                             : QStringLiteral("已添加标签（说明：%1）。").arg(note));
        return;
    }
    if (action == QLatin1String("detect_clips")) {
        const QString path = m_playerWidget->currentFilePath();
        if (path.isEmpty()) {
            reply(QStringLiteral("请先打开一个视频再检测标签。"));
            return;
        }
        QString guidance = cmd.guidance;
        if (guidance.trimmed().isEmpty())
            guidance = cmd.params.value(QStringLiteral("guidance")).toString();
        runClipKeywords(path, guidance);
        reply(QStringLiteral("已加入「检测标签」任务（进度见底部任务队列）。"));
        return;
    }
    if (action == QLatin1String("review_papers")) {
        // 篇名模糊匹配文献库：keyword 原话里含哪几篇名就匹配哪几篇（2~8 篇）
        const QStringList all = PdfDocStore::instance().allPapers();
        QString hint = cmd.keyword;
        if (hint.trimmed().isEmpty())
            hint = cmd.params.value(QStringLiteral("papers")).toString();
        QStringList picked;
        for (const QString &pdf : all) {
            const QString base = QFileInfo(pdf).completeBaseName();
            const QStringList tokens = hint.split(
                QRegularExpression(QStringLiteral("[，,、;；\\s]+")), Qt::SkipEmptyParts);
            for (const QString &t : tokens) {
                const QString w = t.trimmed();
                if (w.size() >= 3 && base.contains(w, Qt::CaseInsensitive)) {
                    picked << pdf;
                    break;
                }
            }
        }
        picked.removeDuplicates();
        if (picked.size() < 2) {
            reply(QStringLiteral("按你点名的篇名只匹配到 %1 篇——请说清 2~8 篇的篇名"
                                 "（例：「把 Attention 和 BERT 做个综述」），"
                                 "或在文献层按住 Ctrl 多选后点「多篇综述」。")
                      .arg(picked.size()));
            return;
        }
        dispatchPaperReview(picked.mid(0, 8));
        reply(QStringLiteral("已开始对 %1 篇文献做跨篇综述，完成后存入知识库。").arg(picked.size()));
        return;
    }
    if (action == QLatin1String("add_papers")) {
        emit m_paperLibrary->addPapersRequested(); // 打开文件选择 → 自动解析入库
        reply(QStringLiteral("已打开文件选择：选好 PDF 即自动解析入库（进度见任务队列）。"));
        return;
    }
    if (action == QLatin1String("paper_references")) {
        // 引用下钻（W4 前半）：当前文献标题 → S2 match → references 列表卡片（可入库）
        const QString pdf = requireOpenPaper();
        if (pdf.isEmpty()) {
            reply(QStringLiteral("请先在文献层打开一篇文献，我才能下钻它的参考文献。"));
            return;
        }
        if (!aiClipAvailable()) {
            reply(QStringLiteral("引用下钻需要在线 API Key（设置 → 在线 API）——列表拉取本身免费，"
                                 "配 Key 后即可入库闭环。"));
            return;
        }
        if (m_litFinder && m_litFinder->busy()) {
            reply(QStringLiteral("已有文献任务在跑，请稍候。"));
            return;
        }
        if (m_litChatReply) {
            ++m_litChatGen;
            LlmUtils::cancelReply(m_litChatReply);
            m_litChatReply = nullptr;
        }
        ensureLitFinder();
        // 标题猜测复用 BibExporter::guessMeta（首页前两行拼合；fallback=文件基名）
        const QString firstPage =
            PdfDocStore::instance().pagesFor(pdf).value(0).text;
        QString title = BibExporter::guessMeta(firstPage, pdf).title;
        if (title.trimmed().isEmpty())
            title = QFileInfo(pdf).completeBaseName();
        ++m_litChatGen;
        m_assistant->setBusy(true, QStringLiteral("正在拉取《%1》的参考文献…").arg(title.left(40)));
        m_litFinder->referencesAsync(title);
        return;
    }
    if (action == QLatin1String("translate_whole")) {
        const QString pdf = requireOpenPaper();
        if (pdf.isEmpty()) {
            reply(QStringLiteral("请先在文献层打开一篇文献，我才能整篇翻译。"));
            return;
        }
        const int added = enqueueTasks({ pdf }, TaskOp::PaperTranslateWhole, pdf);
        reply(added > 0 ? QStringLiteral("已加入「整篇翻译」任务（逐页翻译+术语表跨页一致，"
                                         "进度见底部任务队列，完成后入知识库）。")
                        : QStringLiteral("整篇翻译任务已在队列中。"));
        return;
    }
    if (action == QLatin1String("search_papers")) {
        // FTS5 全文检索（W2 溯源底座）：命中页+片段，[第N页] 可点跳转
        QString kw = cmd.keyword;
        if (kw.trimmed().isEmpty())
            kw = cmd.params.value(QStringLiteral("keyword")).toString();
        if (kw.trimmed().isEmpty()) {
            reply(QStringLiteral("请说检索词（例：「在文献里搜 attention」）。"));
            return;
        }
        if (!PdfDocStore::instance().fullTextAvailable()) {
            reply(QStringLiteral("全文检索不可用（本机 SQLite 不带 FTS5），其余功能不受影响。"));
            return;
        }
        const auto hits = PdfDocStore::instance().ftsSearch(kw, 20);
        if (hits.isEmpty()) {
            reply(QStringLiteral("文献库全文检索「%1」无命中。").arg(kw.toHtmlEscaped()));
            return;
        }
        // 按篇聚合（每篇列命中页），片段取首个命中
        QString body = QStringLiteral("全文检索「%1」命中 %2 处：<br>")
                           .arg(kw.toHtmlEscaped(), QString::number(hits.size()));
        QSet<QString> seen;
        QStringList docs;
        for (const auto &h : hits) {
            body += QStringLiteral("· 《%1》第%2页：…%3…<br>")
                        .arg(QFileInfo(h.path).completeBaseName().toHtmlEscaped())
                        .arg(h.page)
                        .arg(h.snippet.toHtmlEscaped());
            if (!seen.contains(h.path)) {
                seen.insert(h.path);
                docs << h.path;
            }
        }
        m_assistant->finishAgentMessage(true, AssistantDialog::linkifyAll(body, docs));
        m_assistant->setBusy(false, QString());
        return;
    }
    if (action == QLatin1String("open_video")) {
        // 模糊匹配课程列表视频名；无参数=最近播放第一个
        QString hint = cmd.keyword;
        if (hint.trimmed().isEmpty())
            hint = cmd.params.value(QStringLiteral("name")).toString();
        const QStringList all = m_courseList->paths();
        QString hit;
        if (hint.trimmed().isEmpty() && !all.isEmpty())
            hit = all.first();
        for (const QString &p : all) {
            const QString base = QFileInfo(p).completeBaseName();
            const QStringList tokens = hint.split(
                QRegularExpression(QStringLiteral("[，,、\\s]+")), Qt::SkipEmptyParts);
            for (const QString &t : tokens) {
                if (t.size() >= 2 && base.contains(t, Qt::CaseInsensitive)) {
                    hit = p;
                    break;
                }
            }
            if (!hit.isEmpty())
                break;
        }
        if (hit.isEmpty()) {
            reply(QStringLiteral("没找到匹配的视频——报个名字（例：「打开二叉树那节课」），"
                                 "或直接在课程列表双击。"));
            return;
        }
        openMediaPath(hit);
        reply(QStringLiteral("已打开《%1》。").arg(QFileInfo(hit).completeBaseName()));
        return;
    }
    if (action == QLatin1String("terms_graph")) {
        // 术语网已下线（2026-10-07 用户定案）：优雅回执并引导到知识库
        openKnowledgeLibrary();
        reply(QStringLiteral("术语网已下线：知识点与出处都在知识库文档里，已为你打开知识库。"));
        return;
    }
    if (action == QLatin1String("open_knowledge")) {
        if (cmd.view == QLatin1String("mindmap")) {
            showMapDialog();
            reply(QStringLiteral("已打开思维导图。"));
            return;
        }
        // summary / doc / cards / points / graph → 打开知识库（文档统一展示面）
        openKnowledgeLibrary();
        reply(QStringLiteral("已打开知识库。"));
        return;
    }
    if (action == QLatin1String("generate_doc")) {
        // 无 Key/材料齐全/缺标签等"未入队"情形如实回进对话，不虚承诺"完成后自动更新"
        const QString outcome = enqueueKnowledgeDoc(path);
        reply(outcome.isEmpty()
                  ? QStringLiteral("正在检查缺失的知识材料并按需生成，完成后知识库自动更新。")
                  : outcome);
        return;
    }
    if (action == QLatin1String("frame")) {
        // 有时间用时间；没有（"现在的画面"）= 当前播放位置——但播放头停在开头
        // （≤1s）时截到的是片头帧没有意义，改为反问时刻
        qint64 t = AgentRules::parseTimeTextMs(
            cmd.timeText.isEmpty() ? m_assistLastUtterance : cmd.timeText);
        const bool hasTime = !cmd.timeText.isEmpty()
                             && AgentRules::parseTimeTextMs(cmd.timeText) >= 0;
        if (t < 0 && m_playerWidget->positionMs() <= 1000 && !hasTime) {
            reply(QStringLiteral("请告诉我要看哪个时刻的画面，例如：「看一下12:30的画面」。"));
            return;
        }
        if (t < 0)
            t = m_playerWidget->positionMs();
        grabAndAttachFrames(path, {t}, true);
        return;
    }
    if (action == QLatin1String("quiz")) {
        // arg 可带题数（"出10道题"→云端 params.count；离线快路径默认 8）
        bool okCount = false;
        const int count = cmd.params.value(QStringLiteral("count")).toInt(&okCount);
        enqueueTasks({path}, TaskOp::Quiz, okCount ? QString::number(count) : QString(), false,
                     QFileInfo(path).fileName());
        reply(QStringLiteral("正在出题，完成后在知识文档「自测题」节查看（对笔记库导出同样有效）。"));
        return;
    }
    if (action == QLatin1String("keyframes")) {
        if (ClipStore::instance().clips(path).isEmpty()) {
            reply(QStringLiteral("该视频还没有标签——先说「AI 自动标签」或按 B 键手动加几个，"
                                 "我再从断点画面里挑重点。"));
            return;
        }
        enqueueTasks({path}, TaskOp::Keyframes, QString(), false, QFileInfo(path).fileName());
        reply(QStringLiteral("正在截取标签画面并由 AI 挑选复习要点，完成后进知识文档「关键画面」节。"));
        return;
    }
    // ---- 答疑（QaAgent 流式作答，答案落成问答笔记文档）----
    if (action == QLatin1String("ask")) {
        if (m_assistQa->busy()) {
            // 上一条还在流式作答：只提示，不 reply()——reply 会关掉正在流的气泡并清 busy，
            // 后续增量又会重开一个新气泡（双气泡错乱）
            m_assistant->appendSystemMessage(QStringLiteral("上一条答疑还在作答中，请稍候。"));
            return;
        }
        if (!m_assistQa->available()) {
            fail(QStringLiteral("答疑需要在线 API Key（设置 → 在线 API）。"
                                "离线时可以试试指令：「生成总结」「搜一下 关键词」「跳到 12:30」。"));
            return;
        }
        m_assistAskedMs = m_playerWidget->positionMs(); // 答疑记录时间戳
        m_assistant->beginAgentMessage();
        m_assistant->setBusy(true, QStringLiteral("正在检索字幕与知识库并作答…"));
        m_assistQa->askAsync(path, cmd.question.isEmpty() ? m_assistLastUtterance : cmd.question,
                             m_assistAskedMs);
        return;
    }

    // ---- 闲聊/用法咨询（在线流式；无 Key 则给能力清单）----
    if (action == QLatin1String("chat") || action == QLatin1String("unknown")) {
        if (action == QLatin1String("unknown") || !m_agent || !m_agent->available()) {
            reply(assistantCapabilityHtml());
            return;
        }
        m_assistant->beginAgentMessage();
        m_assistant->setBusy(true, QStringLiteral("思考中…"));
        const int gen = ++m_assistChatGen;
        // 提问时锁定视频：回答流式期间切走，完成回调的"切走不嵌帧"守卫才有真值可比
        const QString chatVideo = m_playerWidget->currentFilePath();
        const QString prompt = QStringLiteral(
            "你是桌面应用「知映」的 AI 助手。知映是一款视频学习播放器，具备：字幕识别与编辑、"
            "内容总结、知识卡片、知识点、思维导图、术语网、AI 自动标签、答疑、字幕搜索、"
            "音频降噪、画质增强、导出等功能。用户在对话窗向你咨询用法或闲聊，"
            "用中文简洁回答（用法问题可适当分点）。\n\n用户说：")
            + m_assistLastUtterance;
        LlmUtils::ChatParams params;
        params.maxNewTokens = 512;
        m_assistChatReply = LlmUtils::postChat(
            prompt, params,
            [this, gen, chatVideo](const QString &full) {
                if (gen != m_assistChatGen || !m_assistant)
                    return;
                m_assistChatReply = nullptr;
                m_assistant->finishAgentMessage(true, linkifyAnswer(full));
                m_assistant->setBusy(false, QString());
                // 回答引用了时间点 → 自动嵌对应画面帧（按提问时的视频，切走即不嵌）
                attachAnswerFrames(chatVideo, full);
            },
            [this, gen](const QString &err) {
                if (gen != m_assistChatGen || !m_assistant)
                    return;
                m_assistChatReply = nullptr;
                m_assistant->finishAgentMessage(
                    false, QStringLiteral("在线作答失败：%1").arg(err.toHtmlEscaped()));
                m_assistant->setBusy(false, QString());
            },
            [this, gen](const QString &full) {
                if (gen != m_assistChatGen || !m_assistant)
                    return;
                m_assistant->appendAgentDelta(full);
            });
        return;
    }

    // ---- 生成类（任务队列）----
    if (action == QLatin1String("subtitle")) {
        if (m_liveSub && m_liveSub->isActiveFor(path)) {
            // 实时识别已在跑：再入队 Subtitle 任务 = 双引擎并行识别同一视频、
            // 互写字幕存储——这正是"队列不碰正在播放的视频"互斥约定要防的事
            reply(QStringLiteral("该视频的实时字幕识别已在进行，无需重复加入任务。"));
            return;
        }
        enqueueTasks({path}, TaskOp::Subtitle, QString(), false, QFileInfo(path).fileName());
        reply(QStringLiteral("已加入「识别字幕」任务，完成后可在字幕面板/字幕编辑器查看。"));
        return;
    }
    // 剩余动作全部是云端生成：未配 Key 直接在对话里说明
    static const QSet<QString> kCloudGen = {
        QStringLiteral("summary"),   QStringLiteral("mindmap"),  QStringLiteral("ai_clips"),
        QStringLiteral("quiz"),      QStringLiteral("keyframes")
    };
    if (!kCloudGen.contains(action)) {
        reply(assistantCapabilityHtml()); // 未知的动作名 → 能力清单兜底
        return;
    }
    if (!aiClipAvailable()) {
        fail(QStringLiteral("该功能需要在线 API Key（设置 → 在线 API，GLM-4-Flash-250414 免费注册即得）。"));
        return;
    }
    // 需要字幕的动作而视频还没有字幕 → 链式：先补字幕，完成后自动续跑本动作
    if (SubtitleStore::instance().cues(path).isEmpty()) {
        AgentCommand followUp = cmd;
        followUp.reply.clear();
        if (m_liveSub && m_liveSub->isActiveFor(path)) {
            // 当前片实时识别正在补字幕：挂链等实时完成（recognitionComplete 触发），
            // 不入队——否则与实时识别双引擎并行（subtitle 动作分支同款守卫）
            m_assistChain.insert(path, followUp);
            reply(QStringLiteral("该视频的实时字幕识别正在进行，完成后会自动继续%1。")
                      .arg(agentActionName(action)));
            return;
        }
        const int added = enqueueTasks({path}, TaskOp::Subtitle, QString(), false,
                                       QFileInfo(path).fileName());
        if (added > 0) {
            m_assistChain.insert(path, followUp);
            reply(QStringLiteral("该视频还没有字幕，我已先加入「识别字幕」任务；"
                                 "完成后会自动继续%1。")
                      .arg(agentActionName(action)));
        } else if (hasActiveTaskFor(path)) {
            // 已有字幕任务在排队/执行（入队去重拦下）：挂上链条等它完成后自动续
            m_assistChain.insert(path, followUp);
            reply(QStringLiteral("该视频还没有字幕，「识别字幕」已在任务队列中；"
                                 "完成后会自动继续%1。")
                      .arg(agentActionName(action)));
        } else {
            // 入队被拒且无在途任务（如此前识别完但字幕被清空）：链条挂不上去，
            // 如实说明，绝不回执"完成后自动继续"然后永远不动
            reply(QStringLiteral("该视频没有字幕，且「识别字幕」暂时无法入队"
                                 "（可在任务队列右键「清空已完成」后重试，或先手动识别）。"));
        }
        return;
    }
    TaskOp op = TaskOp::Summary;
    QString arg;
    if (action == QLatin1String("summary")) {
        op = TaskOp::Summary;
        // 有可抓帧断点即默认结合断点画面（总览勾选框已删，画面是总结的默认增强）
        for (const Clip &c : ClipStore::instance().clips(path))
            if (c.isFrameSource()) {
                arg = QStringLiteral("frames");
                break;
            }
    } else if (action == QLatin1String("mindmap")) {
        op = TaskOp::MindMap;
    } else { // ai_clips
        op = TaskOp::AiClip;
        arg = cmd.guidance; // 关注点引导（空=自动按题目/知识点切分）
    }
    const int added = enqueueTasks({path}, op, arg, false, QFileInfo(path).fileName());
    if (added > 0)
        reply(QStringLiteral("已加入「%1」任务，完成后知识库自动更新。")
                  .arg(taskOpName(op)));
    else
        reply(QStringLiteral("「%1」已在任务队列中，正在等待执行。").arg(taskOpName(op)));
}

// 「生成/更新知识文档」：检查该视频缺失的知识材料并按需入队（已有材料不重跑）。
// 总结→知识点→导图的自动链在任务完成后接力，因此总结缺失时只入队总结；
// 已有总结而知识点/导图缺失时直接补。
QString MainWindow::enqueueKnowledgeDoc(const QString &path)
{
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频"), 4000);
        return QStringLiteral("请先打开一个视频");
    }
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("生成知识材料需要在线 API Key（设置 → 在线 API）"), 5000);
        return QStringLiteral("生成知识材料需要在线 API Key（设置 → 在线 API）");
    }
    QString sum;
    qint64 sz = 0, mt = 0;
    const bool hasSummary = HistoryStore::instance().summaryTextFor(path, &sum, &sz, &mt)
                            && !sum.trimmed().isEmpty();
    const bool hasCards = CardStore::instance().countFor(path) > 0;
    const bool hasPoints = KnowledgeStore::instance().countFor(path) > 0;
    MindMap::Node root;
    const bool hasMap = MindMapStore::instance().get(path, &root);
    const bool hasKeyframes = DocAssetStore::instance().hasKeyframes(path);

    if (hasSummary && hasCards && hasPoints && hasMap && hasKeyframes) {
        showStatusMessage(QStringLiteral("知识材料已齐全，文档已是最新"), 4000);
        return QStringLiteral("知识材料已齐全，文档已是最新");
    }
    QStringList missing;
    if (!hasSummary) {
        missing << QStringLiteral("内容总结");
        enqueueTasks({path}, TaskOp::Summary, QString(), true, QFileInfo(path).fileName());
        // 知识点/导图由完成接力入队（只在 ok 后接棒，总结失败不空转云端）——
        // 此时若在此预排会带着 waitOps 门在总结失败后照跑，故保留接力方式
    } else {
        // 总结已就绪：知识点 → 导图 按依赖序预排在卡片/关键画面之前——
        // 导图只依赖总结+知识点，此前接力式入队把它压到队尾、全链最后才出图（2026-10-18）
        QVector<TaskOp> mapGate;
        if (!hasPoints) {
            missing << QStringLiteral("知识点");
            enqueueTasks({path}, TaskOp::Knowledge, QString(), true,
                         QFileInfo(path).fileName());
            mapGate << TaskOp::Knowledge; // 导图等知识点抽完（材料才齐）
        }
        if (!hasMap) {
            missing << QStringLiteral("思维导图");
            enqueueTasks({path}, TaskOp::MindMap, QString(), true, QFileInfo(path).fileName(),
                         mapGate);
        }
    }
    if (!hasCards) {
        missing << QStringLiteral("知识卡片");
        enqueueTasks({path}, TaskOp::Cards,
                     AppSettings::cardsWithFrames() ? QStringLiteral("frames") : QString(), true,
                     QFileInfo(path).fileName());
    }
    // 关键画面自动补缺（用户拍板：画面进编排、题目只按需）——有断点才有候选帧
    if (!hasKeyframes) {
        ClipStore::instance().loadClips(path);
        bool hasFrameSource = false;
        for (const Clip &c : ClipStore::instance().clips(path))
            if (c.isFrameSource()) {
                hasFrameSource = true;
                break;
            }
        if (hasFrameSource) {
            missing << QStringLiteral("关键画面");
            enqueueTasks({path}, TaskOp::Keyframes, QString(), true,
                         QFileInfo(path).fileName());
        }
    }
    if (missing.isEmpty()) {
        // 只差关键画面且没有可取帧的标签：没任务可加，如实说明而不是报"已加入"空清单
        showStatusMessage(
            QStringLiteral("知识材料已齐全；关键画面需先添加标签（断点）才有候选帧"), 5000);
        return QStringLiteral("知识材料已齐全；关键画面需先添加标签（断点）才有候选帧");
    }
    showStatusMessage(QStringLiteral("已加入生成任务：%1（完成后知识文档自动更新）")
                          .arg(missing.join(QStringLiteral("、"))),
                      6000);
    Logger::instance().info(QStringLiteral("知识文档生成编排：%1 — 缺 %2")
                                .arg(QFileInfo(path).fileName(), missing.join(QStringLiteral("、"))));
    return QString(); // 已入队
}

// 「高级编辑」：知识点管理表弹窗（非模态；批量增删改。日常维护走对话 maintain 指令）。
// 仅云端路径可用（离线规则不解析维护语句）；找不到目标时回执说明，绝不猜。
// ---- 文献检索与对比（AI 助手工具层）：S2/arXiv 取元数据 → LLM 依材料点评/对比 ----
// ---- → 结果卡片附「📥 入库」链接（下载 PDF 挂讲义，复用讲义解析链路） ----

// 单篇文献卡片（检索回答尾部；idx 对应 m_litResults 下标，入库链接经 paperdl:// 送回）
QString MainWindow::paperCardHtml(int idx) const
{
    if (idx < 0 || idx >= m_litResults.size())
        return QString();
    const PaperInfo &p = m_litResults.at(idx);
    const QStringList &as = p.authors;
    QString authorText = as.isEmpty()
                             ? QStringLiteral("作者未知")
                             : (as.size() <= 3 ? as.join(QStringLiteral("、"))
                                               : as.mid(0, 3).join(QStringLiteral("、"))
                                                     + QStringLiteral(" 等"));
    // 元数据行：年份/venue/被引数（-1=该源无此数据，如实显示）
    QString meta;
    if (p.year > 0)
        meta += QString::number(p.year);
    if (!p.venue.isEmpty())
        meta += (meta.isEmpty() ? QString() : QStringLiteral(" · ")) + p.venue;
    if (p.citationCount >= 0)
        meta += (meta.isEmpty() ? QStringLiteral("被引 ") : QStringLiteral(" · 被引 "))
                + QString::number(p.citationCount);
    if (p.source == QLatin1String("arxiv"))
        meta += (meta.isEmpty() ? QString() : QStringLiteral(" · "))
                + QStringLiteral("预印本（无引用数据）");

    QString html = QStringLiteral(
                       "<div style=\"margin:4px 0; padding:5px 8px; background:#2b2b2b;"
                       " border:1px solid #3a3a3a; border-radius:4px;\">"
                       "<b>%1. %2</b><br>"
                       "<span style=\"color:#9E9E9E;\">%3%4</span><br>")
                       .arg(QString::number(idx + 1), p.title.toHtmlEscaped(),
                            authorText.toHtmlEscaped(),
                            meta.isEmpty() ? QString()
                                           : QStringLiteral("<br><span style=\"color:#9E9E9E;\">")
                                                 + meta.toHtmlEscaped() + QStringLiteral("</span>"));
    if (!p.pdfUrl.isEmpty())
        html += QStringLiteral("<a href=\"paperdl://%1\" style=\"color:#8BC7A0;\">📥 入库"
                               "（下载 PDF 挂到当前视频讲义）</a>")
                    .arg(idx);
    html += QStringLiteral("</div>");
    return html;
}

QString MainWindow::papersMaterialHtml() const
{
    QString html;
    for (int i = 0; i < m_litResults.size(); ++i)
        html += paperCardHtml(i);
    return html;
}

// LLM 对比回答里的 Markdown 管道表格 → <table>（对话窗已带 table 样式）。
// 只认以 | 开头的连续行：首行为表头、第二行若为分隔符则跳过；其余行文原样保留
static QString mdTableToHtml(const QString &text)
{
    static const QRegularExpression tableLine(
        QStringLiteral("^\\s*\\|.*\\|\\s*$"));
    QStringList outLines;
    QStringList rows;      // 当前连续表格块
    bool first = true;
    const auto flush = [&rows, &outLines, &first]() {
        if (!rows.isEmpty()) {
            QString html = QStringLiteral("<table>");
            for (const QString &row : rows) {
                if (QRegularExpression(QStringLiteral("^\\s*\\|[\\s:\\-|]+\\|\\s*$")).match(row).hasMatch())
                    continue; // 表头分隔行（|---|---|）
                html += QStringLiteral("<tr>");
                for (const QString &cell : row.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
                    const QString c = cell.trimmed().toHtmlEscaped();
                    html += first ? QStringLiteral("<th>%1</th>").arg(c)
                                  : QStringLiteral("<td>%1</td>").arg(c);
                }
                html += QStringLiteral("</tr>");
                first = false;
            }
            html += QStringLiteral("</table>");
            outLines << html;
            rows.clear();
        }
    };
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (tableLine.match(line).hasMatch()) {
            rows << line;
        } else {
            flush();
            first = true;
            outLines << line;
        }
    }
    flush();
    return outLines.join(QLatin1Char('\n'));
}

// 懒建文献检索组件 + 全部信号一次性接线（lambda 版 connect 不能用 UniqueConnection
// 去重——重复 connect 会叠加回调，故集中在此，dispatch/handle 只发命令不接线）
void MainWindow::ensureLitFinder()
{
    if (m_litFinder)
        return;
    m_litFinder = new LiteratureFinder(this);
    // 统一失败收尾：检索/对比失败 → 对话窗错误气泡（下载失败另有更轻的系统提示）
    connect(m_litFinder, &LiteratureFinder::failed, this, [this](const QString &reason) {
        if (m_assistant && m_assistant->isBusy()) {
            m_assistant->finishAgentMessage(false, reason.toHtmlEscaped());
            m_assistant->setBusy(false, QString());
        } else {
            showStatusMessage(reason, 6000);
        }
    });
    // 检索完成 → 组材料喂 LLM 流式点评（迟到防污染：stopRequested/newChat 已停 finder，
    // 迟到回调不再触发；流式失败闭包带 isBusy 守卫防串台）
    connect(m_litFinder, &LiteratureFinder::searchFinished, this,
            [this](const QString &query, const QVector<PaperInfo> papers, const QString &source) {
                if (!m_assistant)
                    return;
                m_litResults = papers;
                if (papers.isEmpty()) {
                    m_assistant->finishAgentMessage(false, QStringLiteral("没有检索到相关文献"));
                    m_assistant->setBusy(false, QString());
                    return;
                }
                // 组检索材料（每篇：标题/作者/年/venue/被引/摘要截断）——LLM 只准依据材料
                QString material = QStringLiteral("检索源：%1，共 %2 篇：\n\n")
                                       .arg(source == QLatin1String("s2")
                                                ? QStringLiteral("Semantic Scholar")
                                                : QStringLiteral("arXiv（预印本元数据，无引用数）"),
                                            QString::number(papers.size()));
                for (int i = 0; i < papers.size(); ++i) {
                    const PaperInfo &p = papers.at(i);
                    material += QStringLiteral(
                                    "[论文%1] 标题：%2\n作者：%3\n年份：%4｜发表：%5｜被引：%6"
                                    "｜高影响力引用：%7\n摘要：%8\n\n")
                                    .arg(QString::number(i + 1), p.title,
                                         p.authors.isEmpty()
                                             ? QStringLiteral("未知")
                                             : p.authors.join(QStringLiteral("、")),
                                         p.year > 0 ? QString::number(p.year)
                                                    : QStringLiteral("未知"),
                                         p.venue.isEmpty() ? QStringLiteral("未记录") : p.venue,
                                         p.citationCount >= 0 ? QString::number(p.citationCount)
                                                              : QStringLiteral("无数据"),
                                         p.influentialCount >= 0
                                             ? QString::number(p.influentialCount)
                                             : QStringLiteral("无数据"),
                                         p.abstract.left(400));
                }
                m_assistant->setBusy(true, QStringLiteral("正在筛选与点评…"));
                LlmUtils::ChatParams params;
                params.maxNewTokens = 2048;
                params.temperature = 0.3;
                const QString prompt = QStringLiteral(
                    "你是学术文献助手。以下是用户检索到的文献材料（含被引数等指标）。"
                    "请只依据材料回答：面向网课学习者推荐最值得读的 3~5 篇，逐条说明理由"
                    "（结合被引数、发表 venue、年份与摘要内容，用 [论文N] 编号引用）；"
                    "禁止编造材料之外的文献或数据；材料不足时如实说明；控制在 600 字内。\n\n"
                    "%1\n检索主题：%2")
                    .arg(material, query);
                m_litChatReply = LlmUtils::postChat(
                    prompt, params,
                    [this, query](const QString &full) {
                        m_litChatReply = nullptr;
                        if (!m_assistant)
                            return;
                        m_assistant->finishAgentMessage(true, linkifyAnswer(full)
                                                                     + QStringLiteral("<br>")
                                                                     + papersMaterialHtml());
                        m_assistant->setBusy(false, QString());
                        // 成稿持久化：入文献卡（知识文档组稿/Obsidian 导出链自动接上）
                        writeLiteratureCard(QStringLiteral("文献检索：%1").arg(query), full);
                    },
                    [this](const QString &err) {
                        m_litChatReply = nullptr;
                        if (!m_assistant)
                            return;
                        m_assistant->finishAgentMessage(
                            false, QStringLiteral("文献点评失败：%1").arg(err.toHtmlEscaped()));
                        m_assistant->setBusy(false, QString());
                    },
                    [this](const QString &soFar) {
                        if (m_assistant)
                            m_assistant->appendAgentDelta(soFar);
                    });
            });
    // 单篇匹配完成 → 对比两步状态机（A → B → 组材料喂 LLM 出对比表）
    connect(m_litFinder, &LiteratureFinder::lookupFinished, this,
            [this](const QString &title, const PaperInfo &paper, const QString &reason) {
                if (!m_assistant)
                    return;
                if (!reason.isEmpty()) {
                    m_assistant->finishAgentMessage(
                        false, QStringLiteral("《%1》：%2").arg(title.toHtmlEscaped(), reason));
                    m_assistant->setBusy(false, QString());
                    return;
                }
                m_comparePapers.append(paper);
                if (m_comparePapers.size() < 2) {
                    m_litFinder->lookupAsync(m_litCompareB); // A 就绪 → 查 B
                    return;
                }
                m_litResults = m_comparePapers; // 对比结果同样可入库（卡片两枚）
                auto describe = [](const PaperInfo &p, const QString &tag) {
                    return QStringLiteral(
                               "[%1] 标题：%2\n作者：%3\n年份：%4｜发表：%5｜被引：%6"
                               "｜高影响力引用：%7\n摘要：%8\n")
                        .arg(tag, p.title,
                             p.authors.isEmpty() ? QStringLiteral("未知")
                                                 : p.authors.join(QStringLiteral("、")),
                             p.year > 0 ? QString::number(p.year) : QStringLiteral("未知"),
                             p.venue.isEmpty() ? QStringLiteral("未记录") : p.venue,
                             p.citationCount >= 0 ? QString::number(p.citationCount)
                                                  : QStringLiteral("无数据"),
                             p.influentialCount >= 0 ? QString::number(p.influentialCount)
                                                     : QStringLiteral("无数据"),
                             p.abstract.left(400));
                };
                const QString material =
                    QStringLiteral("文献A：\n%1\n\n文献B：\n%2")
                        .arg(describe(m_comparePapers.at(0), QStringLiteral("A")),
                             describe(m_comparePapers.at(1), QStringLiteral("B")));
                m_assistant->setBusy(true, QStringLiteral("正在对比分析…"));
                LlmUtils::ChatParams params;
                params.maxNewTokens = 2048;
                params.temperature = 0.3;
                const QString prompt = QStringLiteral(
                    "你是学术文献评审助手。以下是从 Semantic Scholar 取到的两篇论文元数据。"
                    "请只依据材料对比两篇论文哪个更精良：\n"
                    "1. 先输出一张 Markdown 管道表格（列：维度/文献A/文献B；行：被引数、年份、"
                    "发表venue、核心方法与贡献、适用场景）——表格各格只准用材料内数据；\n"
                    "2. 表格后给一行结论（「结论：文献A/B 更精良，因为…」引用具体数字）；\n"
                    "3. 除表格与结论外不要输出其它内容；材料不足的格子如实写「材料未提供」。\n\n%1")
                    .arg(material);
                m_litChatReply = LlmUtils::postChat(
                    prompt, params,
                    [this](const QString &full) {
                        m_litChatReply = nullptr;
                        if (!m_assistant)
                            return;
                        // 表格行转 HTML（对话窗已带 table 样式）+ 结果卡片（可入库）
                        m_assistant->finishAgentMessage(true, linkifyAnswer(mdTableToHtml(full))
                                                                     + QStringLiteral("<br>")
                                                                     + papersMaterialHtml());
                        m_assistant->setBusy(false, QString());
                        // 对比成稿持久化：入文献卡（Markdown 表格原样存，知识文档渲染走 mdrender）
                        writeLiteratureCard(
                            QStringLiteral("文献对比：%1 vs %2").arg(m_litResults.value(0).title,
                                                                    m_litResults.value(1).title),
                            full);
                    },
                    [this](const QString &err) {
                        m_litChatReply = nullptr;
                        if (!m_assistant)
                            return;
                        m_assistant->finishAgentMessage(
                            false, QStringLiteral("文献对比失败：%1").arg(err.toHtmlEscaped()));
                        m_assistant->setBusy(false, QString());
                    },
                    [this](const QString &soFar) {
                        if (m_assistant)
                            m_assistant->appendAgentDelta(soFar);
                    });
    // 引用下钻完成（W4 前半，2026-11-16）：结果集填 m_litResults → 卡片链复用（可入库），
    // 列表直出不加 LLM 点评（诚实简洁——引用列表本身就是结构化数据）
    connect(m_litFinder, &LiteratureFinder::referencesFinished, this,
            [this](const QString &title, const QVector<PaperInfo> &refs, const QString &reason) {
                if (!m_assistant)
                    return;
                if (!reason.isEmpty()) {
                    m_assistant->finishAgentMessage(
                        false, QStringLiteral("《%1》引用下钻失败：%2")
                                   .arg(title.toHtmlEscaped(), reason.toHtmlEscaped()));
                    m_assistant->setBusy(false, QString());
                    return;
                }
                if (refs.isEmpty()) {
                    m_assistant->finishAgentMessage(
                        true, QStringLiteral("《%1》在 Semantic Scholar 没有引用记录"
                                             "（太新或收录不全）。")
                                 .arg(title.toHtmlEscaped()));
                    m_assistant->setBusy(false, QString());
                    return;
                }
                m_litResults = refs; // 卡片链复用（paperdl:// 入库走同一管线）
                const QString head =
                    QStringLiteral("《%1》的参考文献 %2 篇（有 PDF 直链的可入库）：<br><br>")
                        .arg(title.toHtmlEscaped(), QString::number(refs.size()));
                m_assistant->finishAgentMessage(true, head + papersMaterialHtml());
                m_assistant->setBusy(false, QString());
                writeLiteratureCard(QStringLiteral("引用下钻：《%1》").arg(title.left(60)),
                                    QStringLiteral("《%1》参考文献 %2 篇，详见对话结果卡片。")
                                        .arg(title, QString::number(refs.size())));
            });
            });
    // 下载完成 → 入库闭环（与 linkHandoutPdf 同管线：link + 解析任务）
    connect(m_litFinder, &LiteratureFinder::downloadFinished, this,
            [this](const QString &pdfPath, const QString &title) {
                const QString video = m_playerWidget->currentFilePath();
                if (!m_assistant)
                    return;
                if (!video.isEmpty()) {
                    PdfDocStore::instance().link(video, pdfPath);
                    enqueueTasks({ video }, TaskOp::ParsePdf, pdfPath, false,
                                 QFileInfo(pdfPath).fileName());
                    m_assistant->appendSystemMessage(
                        QStringLiteral("《%1》已入库讲义，解析任务进行中——完成后即可就文献内容提问"
                                       "（答案带页码引用）。")
                            .arg(title.toHtmlEscaped()));
                    Logger::instance().info(QStringLiteral("文献入库：%1 ← %2")
                                                .arg(QFileInfo(video).fileName(), pdfPath));
                } else {
                    m_assistant->appendSystemMessage(
                        QStringLiteral("《%1》已下载到 %2（当前无打开的视频，未挂讲义；"
                                       "打开视频后可在讲义页手动关联）")
                            .arg(title.toHtmlEscaped(), pdfPath.toHtmlEscaped()));
                }
            });
    connect(m_litFinder, &LiteratureFinder::downloadProgress, this, [this](int pct) {
        showStatusMessage(QStringLiteral("文献下载中… %1%").arg(pct), 1500);
    });
}

// 查文献：检索 → 材料喂 LLM 流式点评（推荐+理由）→ 回答尾部附结果卡片（可入库）
void MainWindow::dispatchFindPapers(const AgentCommand &cmd)
{
    const QString query = cmd.keyword.trimmed();
    const auto replyText = [this](const QString &t) {
        if (m_assistant) {
            m_assistant->finishAgentMessage(true, t);
            m_assistant->setBusy(false, QString());
        }
    };
    if (query.isEmpty()) {
        replyText(QStringLiteral("请告诉我要检索的主题或论文标题（如「查一下 transformer 相关论文」）。"));
        return;
    }
    if (!aiClipAvailable()) {
        replyText(QStringLiteral("文献点评需要在线 API Key（设置 → 在线 API）；检索本身免费，"
                                 "配 Key 后即可让 AI 帮你筛选与点评。"));
        return;
    }
    if (m_litFinder && m_litFinder->busy()) {
        replyText(QStringLiteral("已有文献任务在跑，请稍候。"));
        return;
    }
    if (m_litChatReply) { // 上一次点评流式未完：作废
        ++m_litChatGen;
        LlmUtils::cancelReply(m_litChatReply);
        m_litChatReply = nullptr;
    }
    ensureLitFinder();
    m_litQuery = query;
    ++m_litChatGen;
    m_assistant->setBusy(true, QStringLiteral("正在检索文献…"));
    m_litFinder->searchAsync(query, 10);
}

// 对比文献：两篇逐一 S2 精确匹配 → 材料喂 LLM（Markdown 管道表格）→ 表转 HTML
void MainWindow::dispatchComparePapers(const AgentCommand &cmd)
{
    const QString a = cmd.keyword.trimmed();
    const QString b = cmd.question.trimmed();
    const auto replyText = [this](const QString &t) {
        if (m_assistant) {
            m_assistant->finishAgentMessage(true, t);
            m_assistant->setBusy(false, QString());
        }
    };
    if (a.isEmpty() || b.isEmpty()) {
        replyText(QStringLiteral("请给出要对比的两篇论文，例如「对比 Attention Is All You Need 和 BERT "
                                 "哪个更精良」。"));
        return;
    }
    if (!aiClipAvailable()) {
        replyText(QStringLiteral("文献对比需要在线 API Key（设置 → 在线 API）。"));
        return;
    }
    if (m_litFinder && m_litFinder->busy()) {
        replyText(QStringLiteral("已有文献任务在跑，请稍候。"));
        return;
    }
    if (m_litChatReply) {
        ++m_litChatGen;
        LlmUtils::cancelReply(m_litChatReply);
        m_litChatReply = nullptr;
    }
    ensureLitFinder();
    m_litCompareB = b;
    m_comparePapers.clear();
    ++m_litChatGen;
    m_assistant->setBusy(true, QStringLiteral("正在查找文献元数据…"));
    m_litFinder->lookupAsync(a);
}

// 「📥 入库」：下载文献 PDF → 挂当前视频讲义 → 入队解析（结果经 ensureLitFinder 的接线回流）
void MainWindow::handlePaperDownload(int idx)
{
    if (idx < 0 || idx >= m_litResults.size()) {
        if (m_assistant)
            m_assistant->appendSystemMessage(
                QStringLiteral("该文献已不在本次检索结果中，请重新检索后再入库。"));
        return;
    }
    const PaperInfo p = m_litResults.at(idx);
    if (m_litFinder && m_litFinder->busy()) {
        if (m_assistant)
            m_assistant->appendSystemMessage(QStringLiteral("已有文献下载在跑，请稍候。"));
        return;
    }
    ensureLitFinder();
    if (m_assistant)
        m_assistant->appendSystemMessage(QStringLiteral("正在下载《%1》的 PDF…")
                                             .arg(p.title.toHtmlEscaped()));
    const QString papersDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                              + QStringLiteral("/papers");
    m_litFinder->downloadPdfAsync(p, papersDir);
}

// ---- 文献层 Agent（L2-L4）：面向「当前打开文献」的深读/速读/翻译 ----
//      材料硬约束=该文献页文本（绝不取视频转写）——与视频层严格分域

// 文献层上下文守卫：返回打开的文献路径；未打开时给对话提示并返回空
QString MainWindow::requireOpenPaper()
{
    const QString pdf = m_paperLibrary ? m_paperLibrary->openPdfPath() : QString();
    if (pdf.isEmpty()) {
        if (m_assistant)
            m_assistant->appendSystemMessage(
                QStringLiteral("请先在文献层双击打开一篇文献，我再针对它工作。"));
        return QString();
    }
    return pdf;
}

// 组当前文献的页材料（预算内逐页拼 [第N页] 段）
QString MainWindow::paperPagesMaterial(const QString &pdfPath, int budget) const
{
    QString material;
    for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdfPath)) {
        if (p.text.trimmed().isEmpty())
            continue;
        const QString block = QStringLiteral("[第%1页]\n%2\n\n").arg(p.page).arg(p.text);
        if (material.size() + block.size() > budget)
            break;
        material += block;
    }
    return material;
}

// 深读双路径材料（P0a 第 2 块，2026-11-14）。路由门控（用户定案）：
//   全文字符 ≤100K 且 估算 token ≤ 60%×128K 窗口 → 全上下文（校准探针实测 40K 字符
//   无损、+1s 预填；100K~40K 之间全上下文）；超门控（学位论文级）→ 分段检索：
//   按问题检索词给页打分取 Top 页拼材料（≤100K 字符封顶），无问题（速读）顺序取前段。
QString MainWindow::paperDeepMaterial(const QString &pdfPath, const QString &question,
                                      int *usedPagesOut, bool *fullContextOut,
                                      int *totalPagesOut) const
{
    QVector<QPair<int, QString>> pages;
    for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdfPath))
        if (!p.text.trimmed().isEmpty())
            pages.append({ p.page, p.text });
    if (totalPagesOut)
        *totalPagesOut = pages.size();
    if (usedPagesOut)
        *usedPagesOut = 0;
    if (fullContextOut)
        *fullContextOut = false;
    if (pages.isEmpty())
        return QString();

    qint64 totalChars = 0;
    QString all;
    for (const auto &pg : pages) {
        totalChars += pg.second.size();
        all += pg.second;
    }
    const bool fullContext = DeepRead::routeFullContext(totalChars, DeepRead::estimateTokens(all));
    if (fullContext) {
        QString material;
        for (const auto &pg : pages)
            material += QStringLiteral("[第%1页]\n%2\n\n").arg(pg.first).arg(pg.second);
        if (usedPagesOut)
            *usedPagesOut = pages.size();
        if (fullContextOut)
            *fullContextOut = true;
        return material;
    }

    // ---- 分段检索路径 ----
    QString material;
    if (question.trimmed().isEmpty()) {
        // 无问题（速读）：顺序取前段（首尾页都保留——标题页与结论页各占一头）
        int used = 0;
        for (int i = 0; i < pages.size(); ++i) {
            const QString block = QStringLiteral("[第%1页]\n%2\n\n").arg(pages[i].first).arg(pages[i].second);
            if (!material.isEmpty() && material.size() + block.size() > DeepRead::kFullContextChars)
                break;
            material += block;
            ++used;
        }
        if (used < pages.size()
            && material.size() + pages.last().second.size() + 16 <= DeepRead::kFullContextChars + 20000) {
            // 尾页（结论）尽量带上：允许少量超预算（模型窗口余量充足）
            material += QStringLiteral("[第%1页]\n%2\n\n").arg(pages.last().first).arg(pages.last().second);
            ++used;
        }
        if (usedPagesOut)
            *usedPagesOut = used;
        return material;
    }
    const QStringList terms = DeepRead::questionTerms(question);
    QVector<QPair<int, int>> scored; // (score, index)
    for (int i = 0; i < pages.size(); ++i) {
        const QString &text = pages[i].second;
        int distinct = 0, total = 0;
        for (const QString &t : terms) {
            const int hits = text.count(t, Qt::CaseInsensitive);
            if (hits > 0) {
                ++distinct;
                total += hits;
            }
        }
        int score = distinct * 3 + total;
        if (i == 0 || i == pages.size() - 1)
            score += 1; // 首页（标题/摘要）与末页（结论）保底纳入候选
        scored.append({ score, i });
    }
    std::sort(scored.begin(), scored.end(),
              [](const QPair<int, int> &a, const QPair<int, int> &b) {
                  return a.first != b.first ? a.first > b.first : a.second < b.second;
              });
    QVector<int> picked;
    int acc = 0;
    for (const auto &sc : scored) {
        const int len = pages[sc.second].second.size() + 16;
        if (acc + len > DeepRead::kFullContextChars)
            continue;
        acc += len;
        picked.append(sc.second);
    }
    if (picked.isEmpty() && !pages.isEmpty())
        picked.append(0); // 全页都超预算的单页怪文档：至少给第一页
    std::sort(picked.begin(), picked.end()); // 按页序拼回（阅读顺序）
    for (int idx : picked)
        material += QStringLiteral("[第%1页]\n%2\n\n").arg(pages[idx].first).arg(pages[idx].second);
    if (usedPagesOut)
        *usedPagesOut = picked.size();
    return material;
}

// 文献层流式公共尾：成稿 → 落 documents（type 专属）→ 对话收尾
void MainWindow::finishPaperDoc(const QString &pdfPath, const QString &type,
                                const QString &title, const QString &body)
{
    if (DocumentStore::instance().upsertDocument(title.left(80), type, pdfPath, body,
                                                 QStringLiteral("{}"))
        > 0)
        Logger::instance().info(QStringLiteral("文献文档已入知识库：%1").arg(title.left(40)));
    if (m_assistant) {
        m_assistant->finishAgentMessage(true,
                                        AssistantDialog::linkifyAll(body, { pdfPath }));
        m_assistant->setBusy(false, QString());
        m_assistant->appendSystemMessage(
            QStringLiteral("✅ 已存入知识库：《%1》").arg(title.toHtmlEscaped()));
    }
}

// 图表页理解（P1，2026-11-16）：扫含 Table/Figure 的页（≤4 页）→ 渲染页图（1000 宽）
// → 视觉模型一次请求逐页产出"表格转 Markdown/图说明"（≤5 图/请求上限内）→
// paper_figures 缓存持久化。失败/超时降级为无图表材料继续深读（诚实日志）。
// 附加材料消费侧必带"可能失真"标注（用户硬约束①）。
void MainWindow::ensureFigureNotes(const QString &pdf, const std::function<void()> &onReady)
{
#ifdef HAVE_QTPDF
    struct PageCand { int page; QString text; };
    QVector<PageCand> cand; // {页号, 页文本}
    for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdf)) {
        if (p.text.contains(QStringLiteral("Table ")) || p.text.contains(QStringLiteral("Figure ")))
            cand.append({ p.page, p.text });
        if (cand.size() >= 4)
            break;
    }
    if (cand.isEmpty()) {
        onReady();
        return;
    }
#ifndef HAVE_QTPDF
    onReady();
    return;
#else
    QPdfDocument doc;
    if (doc.load(pdf) != QPdfDocument::Error::None) {
        onReady();
        return;
    }
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/figures/%1")
              .arg(QString::fromUtf8(
                  QCryptographicHash::hash(pdf.toUtf8(), QCryptographicHash::Md5).toHex().left(12)));
    QDir().mkpath(dir);
    QStringList jpgs, pageMarks;
    for (const auto &c : cand) {
        const QSizeF ps = doc.pagePointSize(c.page - 1);
        const QSize target(1000, qMax(200, int(1000 * ps.height() / qMax<qreal>(ps.width(), 1))));
        const QImage img = doc.render(c.page - 1, target);
        const QString jpg = QDir(dir).filePath(QStringLiteral("p%1.jpg").arg(c.page));
        if (!img.save(jpg, "JPG", 82))
            continue;
        jpgs << jpg;
        pageMarks << QString::number(c.page);
    }
    if (jpgs.isEmpty()) {
        onReady();
        return;
    }
#endif // HAVE_QTPDF
    const QString prompt = QStringLiteral(
        "以下是论文《%1》第 %2 页的页图（按此顺序）。请逐页描述其中的表格与图："
        "表格转成 Markdown 数据（表头+行，数值照抄），图说明类型/坐标轴/趋势。"
        "每页一段，以「[第N页]」开头（N=对应页号）；只描述图上可见内容，"
        "看不清或不确定处写「（不清晰）」，绝不编造数据。")
        .arg(QFileInfo(pdf).completeBaseName(), pageMarks.join(QStringLiteral("、")));
    LlmUtils::ChatParams vp;
    vp.maxNewTokens = 1024; // glm-4v-flash 输出上限（2048 实测 HTTP 400——与 pdfocr 同款坑）
    vp.temperature = 0.1;
    QPointer<MainWindow> guard(this);
    const int gen = m_litChatGen;
    m_litChatReply = LlmUtils::postVisionChat(
        prompt, jpgs, vp,
        [this, guard, gen, pdf, jpgs, onReady](const QString &full) {
            m_litChatReply = nullptr;
            for (const QString &j : jpgs)
                QFile::remove(j); // 页图用完即弃（描述已持久化）
            if (gen != m_litChatGen || !guard)
                return;
            // 解析「[第N页] 描述」行 → pages_json 持久化
            QJsonArray arr;
            static const QRegularExpression lineRe(
                QStringLiteral("\\[第\\s*(\\d{1,4})\\s*页\\]\\s*([^\\n]+)"));
            auto it = lineRe.globalMatch(full);
            while (it.hasNext()) {
                const auto m = it.next();
                QJsonObject o;
                o.insert(QStringLiteral("page"), m.captured(1).toInt());
                o.insert(QStringLiteral("desc"), m.captured(2).trimmed());
                arr.append(o);
            }
            HistoryStore::instance().setPaperFigures(
                pdf, QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
            Logger::instance().info(
                QStringLiteral("图表理解完成：《%1》产出 %2 页描述")
                    .arg(QFileInfo(pdf).completeBaseName())
                    .arg(arr.size()));
            onReady();
        },
        [this, guard, gen, pdf, jpgs, onReady](const QString &err) {
            m_litChatReply = nullptr;
            for (const QString &j : jpgs)
                QFile::remove(j);
            if (gen != m_litChatGen || !guard)
                return;
            // 降级：无图表材料继续深读（诚实日志，不打断用户）
            Logger::instance().warn(
                QStringLiteral("图表理解失败（降级为纯文本深读）：%1").arg(err));
            onReady();
        });
#else
    Q_UNUSED(pdf);
    onReady();
#endif
}

// L2 文献层深读问答（双路径路由 + 证据卡，P0a 第 2 块 2026-11-14）：
//   · 材料路由走 paperDeepMaterial——短文全上下文，长文按问题检索页（诚实注明 N/M 页）；
//   · 回答正文每条结论句末 [第N页] 锚点；正文之后要求模型附「依据片段」节（逐字引用），
//     程序逐条做原文子串核验：通过才保留并链接化，编造片段剔除（抗幻觉纪律）；
//   · usage token 记日志——中英文字符↔token 换算系数运行时持续校准。
void MainWindow::dispatchPaperAsk(const QString &question)
{
    const QString pdf = requireOpenPaper();
    if (pdf.isEmpty())
        return;
    // 防御：目前仅经意图链进入（助手必已开），但 beginAgentMessage 不容空实例
    if (!m_assistant)
        openAssistant();
    if (!aiClipAvailable()) {
        if (m_assistant) {
            m_assistant->appendSystemMessage(QStringLiteral("文献深读需要在线 API Key（设置 → 在线 API）。"));
        }
        return;
    }
    if (m_litChatReply) {
        ++m_litChatGen;
        LlmUtils::cancelReply(m_litChatReply);
        m_litChatReply = nullptr;
    }
    int usedPages = 0, totalPages = 0;
    bool fullContext = false;
    const QString material = paperDeepMaterial(pdf, question, &usedPages, &fullContext, &totalPages);
    if (material.trimmed().isEmpty()) {
        if (m_assistant)
            m_assistant->appendSystemMessage(
                QStringLiteral("这篇文献还没有可检索的文本（解析为空或纯扫描件）。"));
        return;
    }
    // 页号→文本（证据卡核验用）
    QHash<int, QString> pageText;
    for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdf))
        if (!p.text.trimmed().isEmpty())
            pageText.insert(p.page, p.text);

    // 图表理解子阶段（P1，2026-11-16）：问题/材料涉及图表且无缓存 → 先视觉理解产出
    // 图表页附加材料（诚实标注"可能失真"），完成回调重入本函数（这次有缓存直接深读）
    const QJsonDocument figDoc =
        QJsonDocument::fromJson(HistoryStore::instance().paperFiguresFor(pdf).toUtf8());
    const bool hasFigCache = figDoc.array().size() > 0;
    const bool wantsFigures =
        !hasFigCache
        && (material.contains(QStringLiteral("Table ")) || material.contains(QStringLiteral("Figure "))
            || material.contains(QStringLiteral("图")) || material.contains(QStringLiteral("表")));
    if (wantsFigures) {
        ++m_litChatGen;
        const int genF = m_litChatGen;
        showStatusMessage(QStringLiteral("正在理解图表页…（视觉模型，可能 10~30 秒）"), 30000);
        ensureFigureNotes(pdf, [this, genF, pdf, question] {
            if (genF != m_litChatGen || !m_assistant)
                return;
            dispatchPaperAsk(question); // 缓存就绪：正常重入深读
        });
        return;
    }

    const QString name = QFileInfo(pdf).completeBaseName();
    ++m_litChatGen;
    const int gen = m_litChatGen;
    m_assistant->beginAgentMessage();
    m_assistant->setBusy(true, QStringLiteral("正在精读《%1》…").arg(name));
    if (!fullContext && totalPages > 0)
        m_assistant->appendSystemMessage(
            QStringLiteral("长文（%1 页）已按问题检索：本次取 %2 页作为材料，其余页未纳入。")
                .arg(totalPages)
                .arg(usedPages));
    LlmUtils::ChatParams params;
    params.maxNewTokens = 2048;
    params.temperature = 0.3;
    qint64 usagePrompt = -1, usageCompletion = -1;
    params.usagePromptTokens = &usagePrompt;
    params.usageCompletionTokens = &usageCompletion;
    const QString scopeNote = fullContext
                                  ? QStringLiteral("全文材料（按页分段）")
                                  : QStringLiteral("与问题最相关的页材料（按页分段）");
    // 图表页附加材料（P1，缓存命中时注入）：诚实标注"来自视觉模型识别，可能失真"
    QString figureBlock;
    {
        const QJsonDocument fd =
            QJsonDocument::fromJson(HistoryStore::instance().paperFiguresFor(pdf).toUtf8());
        if (fd.array().size() > 0) {
            figureBlock +=
                QStringLiteral("【图表页附加材料｜来自视觉模型识别，可能失真——"
                               "涉及图表的结论请优先核对文字材料】\n");
            for (const QJsonValue &v : fd.array()) {
                const QJsonObject o = v.toObject();
                figureBlock += QStringLiteral("[第%1页] %2\n")
                                   .arg(o.value(QStringLiteral("page")).toInt())
                                   .arg(o.value(QStringLiteral("desc")).toString());
            }
            figureBlock += QLatin1Char('\n');
        }
    }
    // 跨会话记忆注入（P0a-3："记得我、能累积"）：上次读到页 + 最近问题摘要进提示词
    const HistoryStore::PaperReading rd = HistoryStore::instance().readingFor(pdf);
    QString memoryBlock;
    if (rd.progressPage > 0 || !rd.memoryJson.isEmpty()) {
        memoryBlock += QStringLiteral("【此前阅读记录（供参考，无需重复）】");
        if (rd.progressPage > 0)
            memoryBlock += QStringLiteral("用户上次读到第 %1 页；").arg(rd.progressPage);
        const QJsonDocument memDoc = QJsonDocument::fromJson(rd.memoryJson.toUtf8());
        if (memDoc.isArray()) {
            QStringList qs;
            for (const QJsonValue &v : memDoc.array())
                qs << v.toString();
            if (!qs.isEmpty())
                memoryBlock += QStringLiteral("此前问过：%1。").arg(qs.join(QStringLiteral("；")));
        }
        memoryBlock += QLatin1Char('\n');
    }
    const QString prompt = QStringLiteral(
        "你是学术文献深读助手。以下是文献《%1》的%2。"
        "请只依据材料回答用户问题：每条结论句末标注 [第N页] 页码（照抄材料页号）；"
        "材料里没有的不要编造；材料不足时如实说明；正文控制在 600 字内。\n"
        "正文之后另起一行输出一节：\n"
        "依据片段：\n"
        "• [第N页] \"不超过 60 字的逐字引用\"\n"
        "（2~5 条；引用必须逐字抄自材料原文，不得改写或概括；材料不足时本节输出：依据片段：（材料未提供））\n\n"
        "%3%4%5\n\n用户问题：%6")
        .arg(name, scopeNote, memoryBlock, figureBlock + material, question);
    const int promptChars = prompt.size();
    m_litChatReply = LlmUtils::postChat(
        prompt, params,
        [this, gen, pdf, pageText, name, usagePrompt, usageCompletion, promptChars,
         fullContext, question](const QString &full) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            // usage 持续校准：字符/token 比例记日志（深读路由系数的低频人工复核源）
            if (usagePrompt > 0)
                Logger::instance().info(
                    QStringLiteral("深读 usage：《%1》 prompt %2 tok / %3 chars（%4 字符/tok）"
                                   "，completion %5 tok｜%6")
                        .arg(name)
                        .arg(usagePrompt)
                        .arg(promptChars)
                        .arg(QString::number(qreal(promptChars) / usagePrompt, 'f', 2))
                        .arg(usageCompletion)
                        .arg(fullContext ? QStringLiteral("全上下文") : QStringLiteral("分段检索")));
            // ---- 证据卡核验：解析「依据片段」节 → 逐条原文子串验证 ----
            QString body = full;
            QString evidenceMd;
            int kept = 0, dropped = 0;
            const int evAt = full.indexOf(QStringLiteral("依据片段"));
            if (evAt >= 0) {
                body = full.left(evAt).trimmed();
                const QVector<QPair<int, QString>> ok =
                    DeepRead::verifyEvidenceLines(full.mid(evAt), pageText, &dropped);
                kept = ok.size();
                if (kept > 0) {
                    evidenceMd = QStringLiteral("\n\n**依据片段**\n");
                    for (const auto &ev : ok)
                        evidenceMd += QStringLiteral("\n- [第%1页] \"%2\"")
                                          .arg(ev.first)
                                          .arg(ev.second.toHtmlEscaped());
                } else if (dropped > 0) {
                    evidenceMd = QStringLiteral("\n\n**依据片段**：模型所附片段均未能在原文逐字定位，已全部剔除。");
                }
            }
            if (dropped > 0)
                m_assistant->appendSystemMessage(
                    QStringLiteral("证据核验：保留 %1 条，剔除 %2 条（未能在原文逐字定位——防幻觉）。")
                        .arg(kept)
                        .arg(dropped));
            // 正文 + 核验后证据卡的页锚点链接化（候选表=本篇文献），对话可点开 PDF 定位
            m_assistant->finishAgentMessage(
                true, AssistantDialog::linkifyAll(body + evidenceMd, { pdf }));
            m_assistant->setBusy(false, QString());
            // 跨会话记忆写回（P0a-3）：问句摘要进 paper_reading.memory_json（最近 5 条），
            // 下次打开这篇文献深读时注入提示词——"记得我、能累积"
            HistoryStore::instance().appendPaperMemory(pdf, question);
        },
        [this, gen](const QString &err) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            m_assistant->finishAgentMessage(
                false, QStringLiteral("深读失败：%1").arg(err.toHtmlEscaped()));
            m_assistant->setBusy(false, QString());
        });
}

// L3 速读笔记：全文材料 → 结构化笔记（背景/方法/结果/结论/一句话点评）→ 落知识库
void MainWindow::dispatchPaperSummarize()
{
    const QString pdf = requireOpenPaper();
    if (pdf.isEmpty())
        return;
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("速读笔记需要在线 API Key（设置 → 在线 API）"), 5000);
        return;
    }
    if (m_litFinder && m_litFinder->busy()) {
        showStatusMessage(QStringLiteral("已有文献任务在跑，请稍候。"), 4000);
        return;
    }
    // 同 dispatchPaperTranslate：窗未开过先建并弹出（beginAgentMessage 需要非空实例）
    if (!m_assistant)
        openAssistant();
    ensureLitFinder();
    const QString name = QFileInfo(pdf).completeBaseName();
    const int gen = ++m_litChatGen;
    m_assistant->beginAgentMessage();
    m_assistant->setBusy(true, QStringLiteral("正在速读《%1》…").arg(name));
    LlmUtils::ChatParams params;
    params.maxNewTokens = 2048;
    params.temperature = 0.3;
    const QString material = paperDeepMaterial(pdf, QString()); // 双路径：短文全文/长文前段+尾页
    const QString prompt = QStringLiteral(
        "你是学术速读助手。以下是一篇论文的全文材料。请只依据材料输出一篇结构化速读笔记，"
        "Markdown 格式，小节固定为：## 背景 / ## 方法 / ## 结果 / ## 结论 / ## 一句话点评。"
        "各小节 2~4 句；只准使用材料内信息，材料不足的小节如实写「材料未提供」。\n\n%1")
        .arg(material);
    m_litChatReply = LlmUtils::postChat(
        prompt, params,
        [this, gen, pdf, name](const QString &full) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            finishPaperDoc(pdf, QStringLiteral("paper_notes"),
                           QStringLiteral("《%1》· 速读笔记").arg(name), full);
        },
        [this, gen](const QString &err) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            m_assistant->finishAgentMessage(
                false, QStringLiteral("速读失败：%1").arg(err.toHtmlEscaped()));
            m_assistant->setBusy(false, QString());
        },
        [this, gen](const QString &soFar) {
            if (gen == m_litChatGen && m_assistant)
                m_assistant->appendAgentDelta(soFar);
        });
}

// L4 对照翻译：当前阅读页 → 原文/译文逐段对照文档（术语一致、公式引用保留）
// 绘图脚本生成+执行（2026-11-14 赛题"代码与绘图脚本生成"通道）：
//   材料=当前文献页文本（双路径路由）→ 云端生成 standalone matplotlib 脚本
//   （数据硬编码、Agg、Noto 中文字体、savefig 到脚本同目录）→ 便携 Python 执行
//   → 图在对话内展示、脚本与说明入知识库（可复现：脚本重跑=同输入同输出）。
void MainWindow::dispatchPaperPlot(const QString &requirement)
{
    const QString pdf = requireOpenPaper();
    if (pdf.isEmpty())
        return;
    // 防御：beginAgentMessage 不容空实例（同 dispatchPaperAsk）
    if (!m_assistant)
        openAssistant();
    if (!aiClipAvailable()) {
        if (m_assistant)
            m_assistant->appendSystemMessage(QStringLiteral("绘图生成需要在线 API Key（设置 → 在线 API）。"));
        return;
    }
    if (!PlotRunner::available()) {
        if (m_assistant)
            m_assistant->appendSystemMessage(PlotRunner::unavailableHint());
        return;
    }
    if (m_litChatReply) {
        ++m_litChatGen;
        LlmUtils::cancelReply(m_litChatReply);
        m_litChatReply = nullptr;
    }
    int usedPages = 0, totalPages = 0;
    const QString material = paperDeepMaterial(pdf, requirement, &usedPages, nullptr, &totalPages);
    if (material.trimmed().isEmpty()) {
        if (m_assistant)
            m_assistant->appendSystemMessage(
                QStringLiteral("这篇文献还没有可检索的文本（解析为空或纯扫描件）。"));
        return;
    }
    const QString name = QFileInfo(pdf).completeBaseName();
    ++m_litChatGen;
    const int gen = m_litChatGen;
    m_assistant->beginAgentMessage();
    m_assistant->setBusy(true, QStringLiteral("正在为《%1》生成绘图脚本…").arg(name));
    const QString req = requirement.trimmed().isEmpty()
                            ? QStringLiteral("（用户未指定：请从材料中选择最有可视化价值的一组数据）")
                            : requirement;
    const QString prompt = QStringLiteral(
        "你是学术绘图助手。以下是文献《%1》的页材料。请按用户需求生成**一个完整可独立运行**"
        "的 Python matplotlib 脚本，把材料中的相关数据画成图。\n"
        "硬性要求：\n"
        "1. 开头：import matplotlib; matplotlib.use(\"Agg\")；用 font_manager 注册中文字体：\n"
        "   from matplotlib import font_manager\n"
        "   font_manager.fontManager.addfont(r\"D:\\Project\\qt-project\\Knowledge_Mapping\\tools\\fonts\\NotoSansCJKsc-Regular.otf\")\n"
        "   matplotlib.rcParams[\"font.family\"] = \"Noto Sans CJK SC\"\n"
        "2. 数据必须**硬编码自材料**（Table/正文数值照抄，禁止编造；材料不足时 print(\"材料未提供所需数据\") 后退出）；\n"
        "3. 结尾必须：fig.savefig(os.path.join(os.path.dirname(os.path.abspath(__file__)), \"plot_output.png\"), dpi=150, bbox_inches=\"tight\")；\n"
        "4. 禁止 plt.show()、禁止联网、禁止 input()；图表有标题与轴标签；\n"
        "5. 只输出一个 ```python 代码块，不要其它解释。\n\n"
        "%2\n\n用户绘图需求：%3")
        .arg(name, material, req);
    LlmUtils::ChatParams params;
    params.maxNewTokens = 4096;
    params.temperature = 0.2;
    LlmUtils::postChat(
        prompt, params,
        [this, gen, pdf, name](const QString &full) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            // ---- 提取 ```python 代码块（无块则整段当脚本试一次，仍失败即报错）----
            QString script;
            static const QRegularExpression blockRe(
                QStringLiteral("```(?:python|py)?\\s*\\n([\\s\\S]*?)```"));
            const auto m = blockRe.match(full);
            script = m.hasMatch() ? m.captured(1) : full;
            if (!script.contains(QStringLiteral("savefig"))) {
                m_assistant->finishAgentMessage(
                    false, QStringLiteral("模型没有产出可执行脚本（未含 savefig）。原始输出：\n%1")
                               .arg(full.left(500).toHtmlEscaped()));
                m_assistant->setBusy(false, QString());
                return;
            }
            // ---- 执行沙箱静态审计（2026-11-15 风险1：云端代码=可执行幻觉；提示词可被
            //      投毒材料绕过，import 白名单+黑名单是结构性防线）----
            const QString violations = PlotRunner::auditScript(script);
            if (!violations.isEmpty()) {
                m_assistant->finishAgentMessage(
                    false, QStringLiteral("脚本未通过沙箱审计，已拒绝执行。违规项：\n%1\n"
                                          "（只允许 matplotlib/numpy 等绘图必需模块；"
                                          "可在对话里说「去掉网络访问重新画」重试）")
                               .arg(violations.toHtmlEscaped()));
                m_assistant->setBusy(false, QString());
                return;
            }
            const QString envStr = PlotRunner::environmentString(); // 版本随脚本入库（可复现凭证）
            // ---- 落盘到独立工作目录（AppData/plots：知识库文档引用图路径，落 %TEMP%
            //      会被系统清理挂掉——审计发现 8；旧轮目录保留最近 5 个，防无限累积）----
            const QString plotsRoot = QStandardPaths::writableLocation(
                                          QStandardPaths::AppDataLocation)
                                      + QStringLiteral("/plots");
            QDir().mkpath(plotsRoot);
            {
                const QFileInfoList olds =
                    QDir(plotsRoot).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot,
                                                  QDir::Time);
                for (int i = 5; i < olds.size(); ++i)
                    QDir(olds.at(i).absoluteFilePath()).removeRecursively();
            }
            const QString workDir = QDir(plotsRoot).filePath(QStringLiteral("p_%1")
                                                                 .arg(QString::number(
                                                                     QDateTime::currentMSecsSinceEpoch())));
            QDir().mkpath(workDir);
            const QString scriptPath = QDir(workDir).filePath(QStringLiteral("plot.py"));
            QFile f(scriptPath);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                m_assistant->finishAgentMessage(false, QStringLiteral("脚本写盘失败：%1").arg(workDir));
                m_assistant->setBusy(false, QString());
                return;
            }
            f.write(script.toUtf8());
            f.close();
            m_assistant->setBusy(true, QStringLiteral("正在执行绘图脚本…"));
            // 旧执行中进程取消（审计发现 5：脚本执行期新派发只作废 gen，旧 python
            // 此前空跑到超时；现在显式 kill）
            if (m_plotRunner)
                m_plotRunner->stop();
            auto *runner = new PlotRunner(this);
            m_plotRunner = runner;
            connect(runner, &PlotRunner::finished, this,
                    [this, runner, gen, pdf, name, script, envStr,
                     scriptPath](const QString &, bool ok, const QString &err) {
                        runner->deleteLater();
                        if (gen != m_litChatGen || !m_assistant)
                            return;
                        if (!ok) {
                            m_assistant->finishAgentMessage(
                                false,
                                QStringLiteral("脚本执行失败。错误尾部：\n%1\n\n"
                                               "（脚本文本已保留，可在对话里说「改一下脚本重新画」重试）")
                                    .arg(err.toHtmlEscaped()));
                            m_assistant->setBusy(false, QString());
                            return;
                        }
                        const QString img = PlotRunner::outputImageFor(scriptPath);
                        // 对话展示：图（可点开）+ 脚本全文（可复现）——确定性产物的双向验证。
                        // 入库走静默（finishPaperDoc 会再次 finishAgentMessage，双收尾冲掉图消息——
                        // 五轮检测 R1 抓到，2026-11-14）：对话只收尾一次，入库仅 upsert+系统提示
                        const QString html =
                            QStringLiteral("绘图完成（脚本已实际执行出图）：\n<br><a href=\"%1\"><img src=\"%1\" width=\"480\" style=\"border:1px solid #444;border-radius:4px;\"></a>")
                                .arg(QUrl::fromLocalFile(img).toString())
                            + QStringLiteral("<br><pre style=\"background:#242424;border:1px solid #3A3A3A;border-radius:4px;padding:8px;\">%1</pre>")
                                  .arg(script.toHtmlEscaped());
                        m_assistant->finishAgentMessage(true, html);
                        m_assistant->setBusy(false, QString());
                        const QString bodyMd =
                            QStringLiteral("## 绘图脚本（已执行出图）\n\n"
                                           "> 执行环境：%1 ｜ 产物：%2\n\n```python\n%3\n```")
                                .arg(envStr, img, script);
                        if (DocumentStore::instance().upsertDocument(
                                QStringLiteral("《%1》· 绘图脚本").arg(name).left(80),
                                QStringLiteral("plot_script"), pdf, bodyMd, QStringLiteral("{}"))
                            > 0)
                            Logger::instance().info(
                                QStringLiteral("绘图脚本已入知识库：《%1》").arg(name));
                        m_assistant->appendSystemMessage(
                            QStringLiteral("✅ 脚本与图已存入知识库（重跑脚本即可复现同图）。"));
                        showStatusMessage(QStringLiteral("绘图完成：图与脚本已入知识库"), 5000);
                    });
            runner->runScriptAsync(scriptPath);
        },
        [this, gen](const QString &err) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            m_assistant->finishAgentMessage(
                false, QStringLiteral("绘图脚本生成失败：%1").arg(err.toHtmlEscaped()));
            m_assistant->setBusy(false, QString());
        });
}

// 多篇综述（2026-11-14 P0b，赛题"综述文本"产物）：2~8 篇文献各取首段材料（每篇 ≤6000
// 字符）单请求合成「对比矩阵 + 综述正文」；[论文N] 编号引用与矩阵行对照——可交互验证
// （每条结论可回溯到具体篇目），材料全部来自解析页文本（同输入同输出）。
void MainWindow::dispatchPaperReview(const QStringList &pdfPaths)
{
    // 结果渲染在助手对话里：窗未开过先建并弹出（原来 !m_assistant 与缺 Key 混在一个
    // 提示里，从文献库右键触发时会误报「需要 API Key」且什么都不做）
    if (!m_assistant)
        openAssistant();
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("多篇综述需要在线 API Key（设置 → 在线 API）"), 5000);
        return;
    }
    if (pdfPaths.size() < 2) {
        showStatusMessage(QStringLiteral("请选中 2~8 篇文献"), 4000);
        return;
    }
    if (pdfPaths.size() > 8) {
        showStatusMessage(QStringLiteral("一次最多 8 篇（当前 %1 篇）").arg(pdfPaths.size()), 5000);
        return;
    }
    if (m_litChatReply) {
        ++m_litChatGen;
        LlmUtils::cancelReply(m_litChatReply);
        m_litChatReply = nullptr;
    }
    // 每篇首段材料（标题页+摘要+引言通常在前 6000 字符内；空解析的篇目剔除）
    QString material;
    QStringList validNames;
    for (const QString &pdf : pdfPaths) {
        const QString text = paperPagesMaterial(pdf, 6000);
        if (text.trimmed().isEmpty()) {
            m_assistant->appendSystemMessage(
                QStringLiteral("《%1》解析为空，已跳过。").arg(QFileInfo(pdf).completeBaseName()));
            continue;
        }
        material += QStringLiteral("【论文%1】%2\n%3\n\n")
                        .arg(validNames.size() + 1)
                        .arg(QFileInfo(pdf).completeBaseName(), text);
        validNames << QFileInfo(pdf).completeBaseName();
    }
    if (validNames.size() < 2) {
        m_assistant->appendSystemMessage(QStringLiteral("有效材料不足 2 篇，无法综述。"));
        return;
    }
    QStringList nameList;
    for (int i = 0; i < validNames.size(); ++i)
        nameList += QStringLiteral("[论文%1] %2").arg(i + 1).arg(validNames.at(i));
    const int gen = ++m_litChatGen;
    m_assistant->beginAgentMessage();
    // 免费档预期管理（审计小项）：长材料+低并发下 429 退避明显，明说避免误以为卡死
    m_assistant->setBusy(true,
                         LlmUtils::cloudTierPaid()
                             ? QStringLiteral("正在综述 %1 篇文献…").arg(validNames.size())
                             : QStringLiteral("正在综述 %1 篇文献…（免费档单请求较长材料，"
                                              "可能需 30~90 秒）")
                                   .arg(validNames.size()));
    LlmUtils::ChatParams params;
    params.maxNewTokens = 4096;
    params.temperature = 0.3;
    const QString prompt = QStringLiteral(
        "你是学术综述助手。以下是 %1 篇文献的材料（每篇带【论文N】编号，含标题页/摘要/引言）。"
        "请输出一篇跨篇综述，Markdown 结构固定：\n\n"
        "## 对比矩阵\n"
        "| # | 论文 | 方法/主题 | 核心贡献 | 适用场景 |\n|---|---|---|---|---|\n"
        "（每篇一行，材料未提供的小格写「材料未提供」）\n\n"
        "## 综述\n"
        "（400~700 字：共同主题、各篇差异与联系、整体趋势；每条关键论断句末标注 [论文N] 编号）\n\n"
        "## 分篇要点\n"
        "（每篇 2~3 条要点，[论文N] 开头）\n\n"
        "规则：只准使用材料内信息，禁止编造；材料不足处如实写「材料未提供」。\n\n%2")
        .arg(validNames.size())
        .arg(material);
    m_litChatReply = LlmUtils::postChat(
        prompt, params,
        [this, gen, pdfPaths, validNames](const QString &full) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            // 头部补篇目索引（[论文N] → 篇名对照，评审可回溯）；正文原样
            QString index;
            for (int i = 0; i < validNames.size(); ++i)
                index += QStringLiteral("- [论文%1] %2\n").arg(i + 1).arg(validNames.at(i));
            const QString body = QStringLiteral("## 篇目索引\n\n%1\n\n%2").arg(index, full);
            finishPaperDoc(pdfPaths.first(), QStringLiteral("paper_review"),
                           QStringLiteral("多篇综述（%1 篇）").arg(validNames.size()), body);
        },
        [this, gen](const QString &err) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            m_assistant->finishAgentMessage(
                false, QStringLiteral("多篇综述失败：%1").arg(err.toHtmlEscaped()));
            m_assistant->setBusy(false, QString());
        });
}

void MainWindow::dispatchPaperTranslate()
{
    const QString pdf = m_paperLibrary ? m_paperLibrary->openPdfPath() : QString();
    if (pdf.isEmpty()) {
        showStatusMessage(QStringLiteral("请先在文献层打开一篇文献"), 5000);
        return;
    }
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("翻译需要在线 API Key（设置 → 在线 API）"), 5000);
        return;
    }
    if (m_litFinder && m_litFinder->busy()) {
        showStatusMessage(QStringLiteral("已有文献任务在跑，请稍候。"), 4000);
        return;
    }
    if (m_litChatReply) {
        ++m_litChatGen;
        LlmUtils::cancelReply(m_litChatReply);
        m_litChatReply = nullptr;
    }
    const int page = m_paperLibrary->currentPage();
    // 当前页文本（从解析页里取；扫描页无文本则如实报）
    QString pageText;
    for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdf))
        if (p.page == page && !p.text.trimmed().isEmpty())
            pageText = p.text;
    if (pageText.trimmed().isEmpty()) {
        showStatusMessage(QStringLiteral("第 %1 页没有可翻译的文本（可能为扫描页，视觉识别后重试）")
                              .arg(page),
                          6000);
        return;
    }
    // 进度/流式/成稿都渲染在助手对话里：窗从未打开过则先建并弹出（m_assistant 就绪，
    // 否则 beginAgentMessage 空指针崩溃——2026-11-16 实锤 0xc0000005 崩溃根因）
    if (!m_assistant)
        openAssistant();
    ensureLitFinder();
    const QString name = QFileInfo(pdf).completeBaseName();
    const int gen = ++m_litChatGen;
    m_assistant->beginAgentMessage();
    m_assistant->setBusy(true, QStringLiteral("正在翻译第 %1 页…").arg(page));
    LlmUtils::ChatParams params;
    params.maxNewTokens = 3072;
    params.temperature = 0.2;
    const QString prompt = QStringLiteral(
        "你是学术翻译。把下面这页论文文本翻译成中文：\n"
        "1. 逐段输出：每个英文原文段落后紧跟其中文翻译段落（译文以「译文：」开头）；\n"
        "2. 专业术语首次出现时括号保留英文原词；公式、引用标记 [N]、变量名原样保留；\n"
        "3. 不增译、不漏段、不总结；只输出译文内容，不要解释。\n\n%1")
        .arg(pageText.left(8000));
    m_litChatReply = LlmUtils::postChat(
        prompt, params,
        [this, gen, pdf, page, name, pageText](const QString &full) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            const QString body = QStringLiteral("## 原文（第 %1 页）\n\n%2\n\n## 中文翻译\n\n%3")
                                     .arg(QString::number(page), pageText, full);
            finishPaperDoc(pdf, QStringLiteral("translate"),
                           QStringLiteral("《%1》· 翻译(第%2页)").arg(name).arg(page), body);
        },
        [this, gen](const QString &err) {
            m_litChatReply = nullptr;
            if (gen != m_litChatGen || !m_assistant)
                return;
            m_assistant->finishAgentMessage(
                false, QStringLiteral("翻译失败：%1").arg(err.toHtmlEscaped()));
            m_assistant->setBusy(false, QString());
        },
        [this, gen](const QString &soFar) {
            if (gen == m_litChatGen && m_assistant)
                m_assistant->appendAgentDelta(soFar);
        });
}


// 画面抓取进对话（frame 指令与回答自动嵌帧共用）：
// announce=true → 抓完作为一条完整回答（截图指令）；false → 附着在上一条回答下方
// （答疑/提炼回答里出现 [MM:SS] 时自动把那几帧亮出来）。工作线程抓帧、代次守卫
// （换视频/新一轮提问即作废），缩放缓存进 thumbDirFor（同秒复用）。
void MainWindow::grabAndAttachFrames(const QString &video, const QVector<qint64> &msList,
                                     bool announce)
{
    if (!m_assistant)
        return;
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty() || video.isEmpty() || !QFileInfo(video).exists()) {
        if (announce) {
            // 必须连同 busy 一起清：finishAgentMessage 只管消息流，不清 busy——
            // frame 指令走到这里时忙碌态是意图解析阶段设的，漏清会把助手
            // 卡在「暂停」按钮态，输入被锁死（用户只能手动点一次暂停解围）
            m_assistant->setBusy(false, QString());
            m_assistant->finishAgentMessage(
                false, QStringLiteral("无法截取画面（未找到 ffmpeg 或视频不可读）"));
        }
        return;
    }
    // 去重 + 夹紧到时长内、上限 4 帧
    QVector<qint64> ms;
    QSet<qint64> seen;
    const qint64 durMs = m_playerWidget->durationMs();
    for (qint64 t : msList) {
        if (durMs > 0)
            t = qBound<qint64>(0, t, qMax<qint64>(0, durMs - 500));
        if (t < 0 || seen.contains(t))
            continue;
        seen.insert(t);
        ms << t;
        if (ms.size() >= 4)
            break;
    }
    if (ms.isEmpty())
        return;
    const int gen = ++m_assistFrameGen;
    m_assistant->setBusy(true, QStringLiteral("正在截取画面…"));
    const QString dir = FrameGrabber::thumbDirFor(video);
    // QPointer 守卫：退出期 MainWindow 析构后 self 变空，池线程不再触碰成员
    QPointer<MainWindow> self = this;
    QtConcurrent::run([self, gen, video, ff, ms, dir, announce]() {
        QVector<QPair<qint64, QString>> frames;
        for (qint64 t : ms) {
            if (!self || gen != self->m_assistFrameGen)
                return; // 换视频/新一轮提问/退出：作废
            const QString jpg = FrameGrabber::grabAt(ff, video, t, 480, dir);
            if (!jpg.isEmpty())
                frames.append({t, jpg});
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, gen, video, frames, announce]() {
                if (gen != self->m_assistFrameGen || !self->m_assistant)
                    return;
                self->m_assistant->setBusy(false, QString());
                if (frames.isEmpty()) {
                    if (announce)
                        self->m_assistant->finishAgentMessage(false,
                                                              QStringLiteral("画面截取失败"));
                    return;
                }
                if (announce) {
                    const QString ts =
                        QStringList({ clipHms(frames.first().first) }).first();
                    self->m_assistant->finishAgentMessage(
                        true, QStringLiteral("已截取 [%1] 的画面（点击图片跳转到该时刻）：")
                                  .arg(ts));
                }
                self->m_assistant->appendAgentImages(frames);
            },
            Qt::QueuedConnection);
    });
}

// 扫回答文本里的 [MM:SS] 引用（≤4 处去重）→ 自动把对应视频帧嵌进对话。
// 仅当前播放视频（切走了就不嵌）；无 ffmpeg 静默跳过。
void MainWindow::attachAnswerFrames(const QString &video, const QString &answerText)
{
    if (!m_assistant || video.isEmpty() || video != m_playerWidget->currentFilePath())
        return;
    if (MediaUtils::findFfmpeg().isEmpty())
        return;
    QVector<qint64> msList;
    QSet<qint64> seen;
    QRegularExpressionMatchIterator it = AssistantDialog::timestampRegex().globalMatch(answerText);
    while (it.hasNext() && msList.size() < 4) {
        const auto m = it.next();
        const qint64 ms = AssistantDialog::timestampMs(m.captured(1));
        if (!seen.contains(ms)) {
            seen.insert(ms);
            msList << ms;
        }
    }
    if (!msList.isEmpty())
        grabAndAttachFrames(video, msList, false);
}

// 答疑成稿收尾：回答里的 [时:分:秒] 引用**就地**内嵌对应画面帧——提炼类回答
// （"提炼全片的各道题"）呈现为"一条文字 + 一张对应画面"，比旧实现"答案后统一
// 附一排帧"更贴合阅读节奏。无引用/无 ffmpeg/视频已切走 → 原样收尾。
// 抓帧在线程池做（同秒复用缩略图缓存），期间流式气泡保持"正在截取对应画面…"；
// 暂停/新对话/新提问经 m_assistFrameGen 作废（busy 由触发方清理）。
void MainWindow::finishQaAnswerWithFrames(const QString &video, const QString &answer)
{
    if (!m_assistant)
        return;
    // 讲义候选表按提问时的视频取（嵌帧回调可能晚于用户切走，currentFilePath 已不可靠）
    const QStringList handoutDocs =
        video.isEmpty() ? QStringList() : PdfDocStore::instance().pdfsForVideo(video);
    const auto finishPlain = [this, &answer, &handoutDocs]() {
        m_assistant->finishAgentMessage(true, AssistantDialog::linkifyAll(answer, handoutDocs));
        m_assistant->setBusy(false, QString());
    };
    if (video.isEmpty() || video != m_playerWidget->currentFilePath()
        || MediaUtils::findFfmpeg().isEmpty()) {
        finishPlain();
        return;
    }
    // 收集回答里的时间引用并去重。上限 48：提炼改为分块通览后长课可出 60+ 条
    // （24 上限会让后半清单裸奔无图）；48 帧首抓约 12 秒（每帧 ~0.2s，
    // 同秒复用缓存，二次提问基本全命中）。
    QVector<qint64> msList;
    QSet<qint64> seen;
    QRegularExpressionMatchIterator it =
        AssistantDialog::timestampRegex().globalMatch(answer);
    while (it.hasNext() && msList.size() < 48) {
        const auto m = it.next();
        const qint64 ms = AssistantDialog::timestampMs(m.captured(1));
        if (!seen.contains(ms)) {
            seen.insert(ms);
            msList << ms;
        }
    }
    if (msList.isEmpty()) {
        finishPlain();
        return;
    }
    const int gen = ++m_assistFrameGen;
    m_assistant->setBusy(true, QStringLiteral("正在截取对应画面…"));
    const QString ff = MediaUtils::findFfmpeg();
    const QString dir = FrameGrabber::thumbDirFor(video);
    const qint64 durMs = m_playerWidget->durationMs();
    // QPointer 守卫：退出期 MainWindow 析构后 self 变空，池线程不再触碰成员
    QPointer<MainWindow> self = this;
    QtConcurrent::run([self, gen, video, ff, msList, dir, durMs, answer, handoutDocs]() {
        QHash<qint64, QString> frames; // 引用时刻ms → 缩略图路径（失败的帧静默跳过）
        for (qint64 t : msList) {
            if (!self || gen != self->m_assistFrameGen)
                return; // 已被暂停/新对话/退出作废
            // 引用是台词起点，板书/画面常稍后才出现：抓取点往后取半秒（与断点
            // 抓帧 start+0.5s 同口径），顺带避开 [00:00] 的片头黑帧（实测 989 字节近黑图）
            qint64 ct = t + 500;
            if (durMs > 0)
                ct = qBound<qint64>(0, ct, qMax<qint64>(0, durMs - 500));
            const QString jpg = FrameGrabber::grabAt(ff, video, ct, 480, dir);
            if (!jpg.isEmpty())
                frames.insert(t, jpg);
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, gen, answer, frames, handoutDocs]() {
                if (gen != self->m_assistFrameGen || !self->m_assistant)
                    return;
                self->m_assistant->finishAgentMessage(
                    true, qaAnswerHtmlWithFrames(answer, frames, handoutDocs));
                self->m_assistant->setBusy(false, QString());
            },
            Qt::QueuedConnection);
    });
}
