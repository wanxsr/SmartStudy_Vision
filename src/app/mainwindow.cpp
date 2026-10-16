#include "mainwindow.h"

#include "mediautils.h"

#include "assistantdialog.h"
#include "cardstore.h"
#include "docexporter.h"
#include "knowledgedocwidget.h"
#include "knowledgehubwidget.h"
#include "knowledgemapwidget.h"
#include "knowledgepointspanel.h"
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
#include "processregistry.h"
#include "protocollink.h"
#include "qaagent.h"
#include "silencedetector.h"
#include "silencestore.h"
#include "silencewidgets.h"
#include "asrhelpers.h"
#include "subtitlecache.h"
#include "subtitleeditorwidget.h"
#include "subtitlestore.h"
#include "taskmanager.h"
#include "taskpanels.h"
#include "exportdialog.h"
#include "helpdialog.h"
#include "historystore.h"
#include "knowledgestore.h"
#include "llamaserver.h"
#include "llmutils.h"
#include "settingsdialog.h"
#include "subtitlecoordinator.h"
#include "summarygenerator.h"
#include "textpolisher.h"
#include "theme.h"
#include "videoenhancer.h"
#include "videoPlayerWidget.h"
#include "videosummarywidget.h"
#include "asrengine.h"

#include <QCloseEvent>
#include <QResizeEvent>
#include <QDialog>
#include <QDir>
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
#include <QUrl>
#include <QVBoxLayout>

namespace {

// 答疑文本 → HTML：转义 + [时:分:秒] 链接化（与 AssistantDialog::linkifyTimestamps 同
// 口径），且带画面的引用在其下方**就地**内嵌可点缩略图——提炼类回答呈现为
// "一条文字 + 一张对应画面"。frames = 引用时刻ms → 缩略图路径。
QString qaAnswerHtmlWithFrames(const QString &answer, const QHash<qint64, QString> &frames)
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
    return out.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
}

} // namespace

// 内容总结成稿：生成完成后落库、打开视频时回填（size/mtime 新鲜度与字幕成稿一致）
void MainWindow::persistSummary(const QString &path, const QString &text)
{
    if (path.isEmpty() || text.isEmpty())
        return;
    const QFileInfo fi(path);
    HistoryStore::instance().setSummaryText(path, text, fi.size(),
                                            fi.lastModified().toMSecsSinceEpoch());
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
    wireSilenceSignals();
    wireTaskSignals();
    wireKnowledgeSignals();
    rebuildRecentMenu();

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
    // 合并态下直接静默拆分（不经 showKnowledgeWindow——那会在退出过程弹知识窗）；
    // 拆完助手 hideEvent 的自动拆分守卫（m_knowledgeAttached=false）即不再触发
    if (m_knowledgeMerged && m_assistant) {
        m_assistant->detachKnowledge();
        m_knowledgeMerged = false;
        if (m_hub)
            m_hub->setParent(this); // detach 把所有权交还：收养回来，避免退出期泄漏
    }
    // 作废在途的对话嵌帧抓帧（池线程捕获 this；不加此行，退出后线程仍会读成员并
    // invokeMethod 打在半析构对象上——上一轮只中止了三条网络链路，漏了这条线程链路）
    ++m_assistFrameGen;
    // 中止助手的在途请求：闲聊流式/意图解析/答疑的回调都捕获了 this，
    // 退出后若网络响应才到，会打在半析构的主窗口上（退出期崩溃）
    if (m_assistChatReply) {
        LlmUtils::cancelReply(m_assistChatReply);
        m_assistChatReply = nullptr;
    }
    if (m_agent)
        m_agent->cancel();
    if (m_assistQa)
        m_assistQa->stop();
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
    // 杀掉校对中/待校对的 llama 进程与排队块（进程不在 ProcessRegistry 里，须显式停）
    if (m_subCoord)
        m_subCoord->shutdownPolish();
    // 任务队列收尾：中止内容总结中/排队的 llama，标记剩余任务取消
    if (m_taskMgr)
        m_taskMgr->stopAll();
    LlamaServer::instance().stop(); // 停常驻本地服务（下次启动再拉起）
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
    auto *rootLayout = new QHBoxLayout(central); // 水平：视频列(拉伸) + 右栏(固定贴合宽)
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // 批量任务管理器：跨面板共享同一队列（GUI 线程调度，重活走后台线程）
    m_taskMgr = new TaskManager(this);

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

    // 主区域：视频列（左，占满剩余宽度）+ 右侧面板标签区（右，固定自适应宽度）。
    // 右栏宽度恒等于标签贴合宽（panelFittedWidth 自动贴合内容），切换只做显示/隐藏——
    // 面板大小不因切换/窗口变化而改变，切换过程不出现黑条（旧分割器+宽度动画的顽疾）。
    // 右栏标签顺序：课程/断点/静音/任务；知识中心独立成窗（工具栏「知识」弹出）；启动默认展开。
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

    // ---- 四页签（原形式）：课程 | 标签 | 静音 | 任务 ----
    QWidget *coursePage = new QWidget(m_rightTabs);
    auto *courseLay = new QVBoxLayout(coursePage);
    courseLay->setContentsMargins(4, 4, 4, 4);
    m_courseList = new CourseListView(coursePage);
    courseLay->addWidget(m_courseList);
    m_rightTabs->addTab(coursePage, QStringLiteral("课程"));

    m_clipMgr = new ClipManagerWidget(m_rightTabs);
    m_rightTabs->addTab(m_clipMgr, QStringLiteral("标签"));
    m_silencePanel = new SilencePanelWidget(m_rightTabs);
    m_rightTabs->addTab(m_silencePanel, QStringLiteral("静音"));
    m_taskQueuePanel = new TaskQueuePanel(m_taskMgr, m_rightTabs);
    m_rightTabs->addTab(m_taskQueuePanel, QStringLiteral("任务"));

    // 知识内容区（独立窗口 showKnowledgeWindow 的宿主内容）：启动挂主窗口下隐藏，
    // 首次打开知识窗口时装入（子视图指针即刻可用）
    m_hub = new KnowledgeHubWidget(this);
    m_hub->hide();
    m_summaryWidget = m_hub->summaryWidget();
    m_docWidget = m_hub->docWidget();

    // 知识点高级编辑面板：批量增删改入口（挂主窗口下隐藏，showPointsEditor 弹出）
    m_pointsPanel = new KnowledgePointsPanel(this);
    m_pointsPanel->hide();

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
    for (QWidget *page : std::initializer_list<QWidget *>{
             m_clipMgr, m_silencePanel, m_taskQueuePanel}) {
        page->setContentsMargins(kPageMargins);
        if (page->layout())
            page->layout()->setContentsMargins(kPageMargins);
    }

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
    // 知识窗口标题条空白处按住 → 系统级拖动移动（与助手窗口同款）
    if (obj == m_knowledgeTitleBar && event->type() == QEvent::MouseButtonPress) {
        auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton && m_knowledgeWindow && m_knowledgeWindow->windowHandle()) {
            m_knowledgeWindow->windowHandle()->startSystemMove();
            return true;
        }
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
    registerAction(QStringLiteral("tool.detect"), toolMenu->addAction(QStringLiteral("检测标签")));
    registerAction(QStringLiteral("tool.silence"), toolMenu->addAction(QStringLiteral("静音分析")));
    // 注：原「知识中心」菜单项已删——知识五视图并入「AI 助手」窗口（2026-10-07 用户定案取代）
    registerAction(QStringLiteral("tool.assistant"),
                   toolMenu->addAction(QStringLiteral("AI 助手")));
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
    registerAction(QStringLiteral("settings.silence"),
                   settingsMenu->addAction(QStringLiteral("静音检测")));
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
                           "<p>智能学习视频分析与复习工具：字幕生成 · 标签导航 · 画质增强 · 静音跳过</p>"
                           "<p>使用 Qt 6 + FFmpeg。</p>"));
    });
    registerAction(QStringLiteral("help.about"), aboutAct);
}

void MainWindow::buildToolBar()
{
    auto *toolBar = addToolBar(QStringLiteral("主工具栏"));
    toolBar->setObjectName(QStringLiteral("mainToolBar"));
    toolBar->setMovable(false);

    // 导入区域（打开与批量导入合一的入口）
    auto *openBtn = new QToolButton(toolBar);
    openBtn->setMinimumSize(90, 30);
    openBtn->setDefaultAction(action(QStringLiteral("file.open")));
    toolBar->addWidget(openBtn);

    toolBar->addSeparator();

    // 处理开关（后续模块接真实逻辑；目前记录状态）
    auto addToggle = [this, toolBar](const QString &name, const QString &text) {
        auto *act = new QAction(text, this);
        act->setObjectName(name);
        act->setCheckable(true);
        registerAction(name, act);
        auto *btn = new QToolButton(toolBar);
        btn->setDefaultAction(act);
        btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
        toolBar->addWidget(btn);
        connect(act, &QAction::toggled, this, [text](bool on) {
            Logger::instance().info(QStringLiteral("%1 开关：%2").arg(text, on ? QStringLiteral("ON") : QStringLiteral("OFF")));
        });
        return act;
    };
    addToggle(QStringLiteral("toggle.enhance"), QStringLiteral("画质增强"));
    addToggle(QStringLiteral("toggle.denoise"), QStringLiteral("降噪"));

    // 静音分析（用户定案：提为工具栏一级入口，放降噪旁边）
    auto *silenceBtn = new QToolButton(toolBar);
    silenceBtn->setText(QStringLiteral("静音分析"));
    silenceBtn->setToolTip(QStringLiteral("分析当前视频的静音段（结果进右栏「静音」页，可开启自动跳过）"));
    silenceBtn->setMinimumSize(80, 30);
    silenceBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    silenceBtn->setDefaultAction(action(QStringLiteral("tool.silence")));
    toolBar->addWidget(silenceBtn);

    // 添加标签（手动断点独立入口；B 键与全屏加标记同走 addManualClip）
    auto *addTagBtn = new QToolButton(toolBar);
    addTagBtn->setText(QStringLiteral("添加标签"));
    addTagBtn->setToolTip(QStringLiteral("在当前播放时刻添加一个标签（快捷键 B），可写一句话说明"
                                         "为什么记它；进度条上出现同色标记"));
    addTagBtn->setMinimumSize(80, 30);
    addTagBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(addTagBtn, &QToolButton::clicked, this, &MainWindow::addManualClip);
    toolBar->addWidget(addTagBtn);

    toolBar->addSeparator();

    // AI 助手提问浮窗 + 知识窗口（两个独立窗口，标题条互开）
    auto *aiBtn = new QToolButton(toolBar);
    aiBtn->setText(QStringLiteral("助手"));
    aiBtn->setToolTip(QStringLiteral("AI 助手提问小窗：生成总结/卡片/导图、搜索字幕、答疑、跳转"));
    aiBtn->setMinimumSize(80, 30);
    aiBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    toolBar->addWidget(aiBtn);
    connect(aiBtn, &QToolButton::clicked, this, &MainWindow::openAssistant);

    auto *kbWinBtn = new QToolButton(toolBar);
    kbWinBtn->setText(QStringLiteral("知识"));
    kbWinBtn->setToolTip(QStringLiteral("知识窗口：总结/卡片/知识点/导图（独立窗口，"
                                        "可边看视频边整理；标题条可打开 AI 助手）"));
    kbWinBtn->setMinimumSize(80, 30);
    kbWinBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    toolBar->addWidget(kbWinBtn);
    connect(kbWinBtn, &QToolButton::clicked, this, &MainWindow::showKnowledgeWindow);

    toolBar->addSeparator();

    auto *exportBtn = new QToolButton(toolBar);
    exportBtn->setText(QStringLiteral("导出"));
    exportBtn->setMinimumSize(80, 30);
    exportBtn->setDefaultAction(action(QStringLiteral("file.export")));
    toolBar->addWidget(exportBtn);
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
                    QStringLiteral("mpeg")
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
    connect(action(QStringLiteral("settings.silence")), &QAction::triggered, this,
            [this]() { openSettings(SettingsDialog::PageSilence); });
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
    const QString filter = QStringLiteral("视频文件 (*.mp4 *.avi *.mkv *.mov *.wmv *.flv *.webm *.m4v *.mpg *.mpeg);;所有文件 (*)");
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
    // 关键词高亮：填了关键词即自动只给关键词着色（无开关），颜色取「设置→字体」的关键词颜色

    // 字幕面板开关：播放器控制栏「字幕面板」按钮（全屏左边）展开/收起字幕编辑器
    // （收起只是不显示，识别与持久化照常进行）
    connect(m_playerWidget, &VideoPlayerWidget::subtitlePanelToggled, this,
            [this](bool on) { applySubtitlePanelSize(on); });

    // 工具菜单：生成字幕
    connect(action(QStringLiteral("tool.subtitle")), &QAction::triggered, this, [this]() {
        startSubtitleGeneration(m_playerWidget->currentFilePath());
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
                // 视频绑定统一走 hub（转发 总览/卡片/知识点 三个子视图；知识点面板
                // 依赖此绑定，否则「新增知识点」永远禁用）
                m_hub->setVideo(path, dur);
                // 磁盘已有该视频的总结 → 直接回填，避免重复生成
                QString cachedSummary;
                if (loadCachedSummary(path, &cachedSummary))
                    m_summaryWidget->presentResult(cachedSummary);
                // 字幕决策（装载缓存/续接识别/补优化/无动作）全部在协调器内
                m_subCoord->handleMediaLoaded(path, dur, m_pendingResumePos);
                // 知识文档页跟随当前播放视频（导图弹窗实例同步）
                if (m_mapDialogView)
                    m_mapDialogView->setCurrentVideo(path);
                // 知识点高级编辑面板绑定当前播放视频（双击出处跳转/新增条目用）
                m_pointsPanel->setVideo(path, dur);
                // AI 助手对话窗顶部视频状态行跟随
                updateAssistantVideoHeader();
            });

    // 总览时间戳 → 播放器跳转（总览只显示当前播放视频，直接 seek）。
    // 生成入口已收敛到 AI 助手对话（面板不放控件，用户定案）。
    connect(m_summaryWidget, &VideoSummaryWidget::seekRequested, this,
            [this](qint64 ms) { m_playerWidget->seekToMs(ms); });

    // 应用已保存的字幕文字颜色/字号/高亮色
    applySubtitleSettings();
    applyEnhanceSettings();
}

void MainWindow::wireSilenceSignals()
{
    connect(m_playerWidget, &VideoPlayerWidget::mediaLoaded, this,
            [this](const QString &path, qint64) { syncSilenceFor(path); });

    connect(m_silencePanel, &SilencePanelWidget::analyzeRequested, this,
            [this](const QString &path) { startSilenceDetection(path); });
    connect(m_silencePanel, &SilencePanelWidget::autoSkipToggled, this,
            &MainWindow::onSilenceSkipToggle);
    connect(m_silencePanel, &SilencePanelWidget::jumpRequested, this, &MainWindow::handleClipJump);
    connect(m_silencePanel, &SilencePanelWidget::clearRequested, this, [this]() {
        const QString path = m_playerWidget->currentFilePath();
        if (!path.isEmpty()) {
            SilenceStore::instance().clearRanges(path);
            m_silencePanel->setAutoSkip(false);
        }
    });

    connect(&SilenceStore::instance(), &SilenceStore::silenceChanged, this,
            [this](const QString &path) {
                if (path == m_playerWidget->currentFilePath())
                    updatePlayerSilenceRegions(path);
            });

    // 增强/降噪/去静音/断点 开关（工具栏唯一入口，菜单不再重复放“画质增强”）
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
    // 「智能去静音」工具栏开关已删除：自动跳过静音统一由「静音分析」页的开关控制
    // 工具菜单：静音分析（对当前视频）
    connect(action(QStringLiteral("tool.silence")), &QAction::triggered, this, [this]() {
        const QString p = m_playerWidget->currentFilePath();
        if (p.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("请先打开一个视频再分析静音"), 4000);
            return;
        }
        startSilenceDetection(p);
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
    connect(m_taskMgr, &TaskManager::runningChanged, this, [this](bool running) {
        if (running)
            showStatusMessage(QStringLiteral("批量任务执行中…可在任务队列取消"), 5000);
    });
    // 队列结构变化（移除任务/清空）→ 若当前视频已无排队/进行中的总结任务则恢复按钮
    connect(m_taskMgr, &TaskManager::tasksChanged, this, [this]() {
        if (!m_summaryWidget)
            return;
        bool active = false;
        for (const TaskItem &t : m_taskMgr->tasks())
            if (t.op == TaskOp::Summary && t.path == m_summaryWidget->videoPath()
                && (t.state == TaskState::Queued || t.state == TaskState::Running)) {
                active = true;
                break;
            }
        if (!active)
            m_summaryWidget->setGenerating(false, QString());
    });
    // 总结任务进度变化 → 同步内容总结面板的状态文字/按钮（排队中→等待字幕→生成中）
    connect(m_taskMgr, &TaskManager::taskChanged, this, [this](int id) {
        if (!m_summaryWidget)
            return;
        for (const TaskItem &t : m_taskMgr->tasks()) {
            if (t.id != id)
                continue;
            if (t.op == TaskOp::Summary && t.path == m_summaryWidget->videoPath()) {
                if (t.state == TaskState::Queued || t.state == TaskState::Running)
                    m_summaryWidget->setGenerating(true, t.info);
                else
                    m_summaryWidget->setGenerating(false, QString());
            }
            break;
        }
    });
    // 总结流式增量 → 边收边显示（切走了的视频不打扰面板；面板自身再做节流与滚动保持）
    connect(m_taskMgr, &TaskManager::summaryPartial, this,
            [this](const QString &path, const QString &markdown) {
                if (m_summaryWidget && path == m_summaryWidget->videoPath())
                    m_summaryWidget->presentPartial(markdown);
            });
}

// 知识内容（AI 助手窗口右侧）：知识文档页 + 知识点高级编辑弹窗 ↔ 播放器/队列/导出。
// （原卡片面板的生成/导出/答疑入口已收敛：生成走文档页按钮与对话，答疑在助手对话列，
//   卡片/知识点数据照常由云端任务写入各 Store，文档页经 changed 信号自动刷新。）
void MainWindow::wireKnowledgeSignals()
{
    // ---- 知识文档页 ----
    // 文档内 [MM:SS] 时间戳点击 → 播放器跳转
    connect(m_docWidget, &KnowledgeDocWidget::seekRequested, this,
            [this](qint64 ms) { m_playerWidget->seekToMs(ms); });
    // 文档内 zhiying:// 链接（导出同款协议）→ 复用协议跳转解析（支持跨视频）
    connect(m_docWidget, &KnowledgeDocWidget::linkActivated, this,
            [this](const QString &url) { openJumpUrl(url); });
    // 「生成/更新文档」→ 检查缺失材料按需入队（enqueueKnowledgeDoc）
    connect(m_docWidget, &KnowledgeDocWidget::generateRequested, this,
            &MainWindow::enqueueKnowledgeDoc);
    connect(m_docWidget, &KnowledgeDocWidget::mindMapRequested, this, &MainWindow::showMapDialog);
    connect(m_docWidget, &KnowledgeDocWidget::advancedEditRequested, this,
            &MainWindow::showPointsEditor);
    // 「导出 .md」= 整合文档（单文件 Markdown）；「Obsidian」= Vault 增量同步
    connect(m_docWidget, &KnowledgeDocWidget::exportDocRequested, this,
            [this](const QString &path) { exportMergedDocument(path); });
    connect(m_docWidget, &KnowledgeDocWidget::exportObsidianRequested, this,
            [this](const QString &path) { exportCardsToObsidian(path); });

    // ---- 知识点高级编辑弹窗 ----
    // 双击出处时间/右键「跳转到该出处」→ 播放器 seek（面板只绑定当前播放视频）
    connect(m_pointsPanel, &KnowledgePointsPanel::seekRequested, this,
            [this](qint64 ms) { m_playerWidget->seekToMs(ms); });

    refreshKnowledgeMap(); // 启动先铺一次（导图弹窗懒创建，此处空跑无害）
}

bool MainWindow::hasActiveTaskFor(const QString &path) const
{
    if (path.isEmpty() || !m_taskMgr)
        return false;
    for (const TaskItem &t : m_taskMgr->tasks()) {
        // 实时字幕监视行、内容总结、AI 自动断点、知识点抽取、知识卡片、思维导图（只读型
        // 操作）、降噪音频（生成期间必须能切回该视频看效果）不参与播放互斥
        if (t.live || t.op == TaskOp::Summary || t.op == TaskOp::AiClip
            || t.op == TaskOp::Knowledge || t.op == TaskOp::Cards || t.op == TaskOp::Denoise
            || t.op == TaskOp::MindMap || t.op == TaskOp::Keyframes
            || t.op == TaskOp::Quiz)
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
                             const QString &note)
{
    if (!m_taskMgr || paths.isEmpty())
        return 0;
    const TaskAddResult r = m_taskMgr->addTasks(paths, op, arg);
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
    if (op == TaskOp::Summary) {
        // 内容总结结果回填（可能已切走视频：path 对上才渲染，否则仅恢复按钮）
        const bool isTarget = path == m_summaryWidget->videoPath();
        if (ok) {
            persistSummary(path, resultText); // 总结成稿落库，下次打开直接回填
            if (isTarget)
                m_summaryWidget->presentResult(resultText);
            else
                m_summaryWidget->setGenerating(false, QString());
            if (m_docWidget && path == m_docWidget->videoPath())
                m_docWidget->refresh(); // 总结是知识文档第一节，成稿后同步刷新
            // 知识地图自动链①：总结成稿 → 若未配 Key 则跳过；静默入队「抽取知识点」
            // （其完成后再接②「生成思维导图」）。Knowledge 不可重跑：已提取过的视频被
            // 去重挡住属预期（阶段2已知限制，需手动清空已完成重跑）
            if (aiClipAvailable() && m_courseList->hasPath(path))
                enqueueTasks({path}, TaskOp::Knowledge, QString(), true);
        } else if (isTarget) {
            m_summaryWidget->presentError(message);
        } else {
            m_summaryWidget->setGenerating(false, QString());
        }
        Logger::instance().info(
            QStringLiteral("内容总结%1：%2 — %3").arg(ok ? "完成" : "失败").arg(name).arg(message));
        return;
    }
    if (!ok) {
        Logger::instance().warn(
            QStringLiteral("批量%1失败：%2 — %3").arg(taskOpName(op)).arg(name).arg(message));
        showStatusMessage(QStringLiteral("批量%1失败：%2").arg(taskOpName(op)).arg(name), 5000);
        // 静音分析失败/被取消：撤回“完成后自动开启跳过”的挂起状态
        if (op == TaskOp::Silence && m_autoSkipPending) {
            m_autoSkipPending = false;
            revertSmartSilenceToggle();
        }
        return;
    }
    // 字幕/断点/静音写的是各自的存储；若是当前播放的视频，字幕还需手动同步到视图
    const bool isCurrent = path == m_playerWidget->currentFilePath();
    if (op == TaskOp::Subtitle && isCurrent)
        syncSubtitlesFor(path);
    // 后台整片识别完成 = “识别完毕” → 固化成稿；AI 优化由配对的「优化字幕」队列任务接棒，
    // 不再在此触发 polishSubtitles（当前片的实时识别走 LiveSubtitleController 那条线）
    // 队列整段识别完成 = 识别完毕（非已保存）：固化进度；若无配对优化任务（自动校对
    // 关闭/模型缺失），识别完毕即视为已保存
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
    }
    // 队列优化任务完成 = 识别+优化都完毕 → 标记“已保存/已校对”并固化成稿
    if (ok && op == TaskOp::Polish) {
        SubtitleStore::instance().setRecognized(path, true);
        SubtitleStore::instance().setComplete(path, true);
        SubtitleStore::instance().setPolished(path, true); // 校对已跑过，重开不再补跑
        persistSubtitles(path);
        if (path == m_playerWidget->currentFilePath())
            syncSubtitlesFor(path); // 校对文本已写回存储，同步当前画面/编辑器
    }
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
    // 静音分析完成：联动“因开启自动去静音而触发的分析”，结果就绪后自动启用跳过
    if (ok && op == TaskOp::Silence && m_autoSkipPending) {
        m_autoSkipPending = false;
        const QVector<SilenceRange> rs = SilenceStore::instance().ranges(path);
        if (isCurrent && !rs.isEmpty()) {
            m_playerWidget->setSilenceSkipEnabled(true);
            updatePlayerSilenceRegions(path);
            showStatusMessage(QStringLiteral("静音分析完成，已自动开启跳过：%1 段").arg(rs.size()),
                              6000);
        } else {
            // 未检出静音，或完成前已切换视频：退回关闭
            revertSmartSilenceToggle();
            showStatusMessage(rs.isEmpty() ? QStringLiteral("未检测到明显静音段，自动去静音未开启")
                                           : QStringLiteral("当前播放的视频已变化，自动去静音未开启"),
                              5000);
        }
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
        // 新设置(字幕颜色/字号、静音阈值、画质增强各段等)立即生效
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
    dlg.selectPage(page);
    dlg.exec();
}

void MainWindow::openHelp()
{
    HelpDialog dlg(this);
    dlg.exec();
}

void MainWindow::syncSilenceFor(const QString &path)
{
    m_silencePanel->setVideoPath(path);
    updatePlayerSilenceRegions(path);
}

void MainWindow::updatePlayerSilenceRegions(const QString &path)
{
    if (path != m_playerWidget->currentFilePath())
        return;
    QVector<QPair<qint64, qint64>> regions;
    const QVector<SilenceRange> ranges = SilenceStore::instance().ranges(path);
    regions.reserve(ranges.size());
    for (const SilenceRange &r : ranges)
        regions << qMakePair(r.start, r.end);
    m_playerWidget->setSilenceRegions(regions);
}

void MainWindow::startSilenceDetection(const QString &path)
{
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频再分析静音"));
        return;
    }
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty()) {
        showStatusMessage(QStringLiteral("未找到 ffmpeg，请在设置中配置 ffmpeg 路径"), 6000);
        Logger::instance().error(QStringLiteral("静音分析需要 ffmpeg，但未找到"));
        return;
    }
    // 一律走任务队列（同一时刻至多一个任务，可拖拽调优先级、可单独取消）
    if (m_taskMgr) {
        enqueueTasks({path}, TaskOp::Silence, QString(), false, QFileInfo(path).fileName());
        Logger::instance().info(QStringLiteral("静音分析入队：%1")
                                    .arg(QFileInfo(path).fileName()));
    }
}

void MainWindow::onSilenceSkipToggle(bool on)
{
    const QString path = m_playerWidget->currentFilePath();
    if (!on) {
        m_autoSkipPending = false;
        m_playerWidget->setSilenceSkipEnabled(false);
        updateStatusBadge();
        return;
    }
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频再开启自动去静音"), 5000);
        revertSmartSilenceToggle();
        updateStatusBadge();
        return;
    }
    // 已有分析结果：直接启用自动跳过
    if (SilenceStore::instance().hasRanges(path)) {
        m_autoSkipPending = false;
        m_playerWidget->setSilenceSkipEnabled(true);
        updatePlayerSilenceRegions(path);
        Logger::instance().info(QStringLiteral("已开启智能去静音：%1").arg(QFileInfo(path).fileName()));
        updateStatusBadge();
        return;
    }
    // 没有结果：自动分析当前视频，完成后再开启（保持开关为开）
    if (MediaUtils::findFfmpeg().isEmpty()) {
        showStatusMessage(QStringLiteral("未找到 ffmpeg，请在设置中配置后再开启自动去静音"), 6000);
        revertSmartSilenceToggle();
        updateStatusBadge();
        return;
    }
    // 已有静音分析任务排队/执行中：复用它结束后的结果
    if (m_taskMgr) {
        bool pending = false;
        for (const TaskItem &t : m_taskMgr->tasks()) {
            if (t.path == path && t.op == TaskOp::Silence
                && (t.state == TaskState::Queued || t.state == TaskState::Running)) {
                pending = true;
                break;
            }
        }
        if (pending) {
            m_autoSkipPending = true;
            showStatusMessage(QStringLiteral("静音分析进行中，完成后将自动开启跳过"), 5000);
            updateStatusBadge();
            return;
        }
    }
    m_autoSkipPending = true;
    startSilenceDetection(path);
    updateStatusBadge();
}

void MainWindow::revertSmartSilenceToggle()
{
    m_silencePanel->setAutoSkip(false);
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

// 导图弹窗数据跟随：视频下拉铺课程列表 + 选中当前播放视频。
// 导图内容自 MindMapStore 读取自刷新（落库/删除信号在 KnowledgeMapWidget 内接线），
// 术语聚合已随术语网下线移除。
void MainWindow::refreshKnowledgeMap()
{
    const QStringList paths = m_courseList ? m_courseList->paths() : QStringList();
    if (m_mapDialogView) {
        m_mapDialogView->setVideoPaths(paths);
        m_mapDialogView->setCurrentVideo(m_playerWidget->currentFilePath());
    }
}

// 「补全提取」：对"已有内容总结但还没有知识点"的课程视频，批量入队「抽取知识点」。
// 只补缺失（Knowledge 任务完成过即被去重挡住，状态栏会说明原因并指引清空后重跑）。
void MainWindow::enqueueKnowledgeBackfill()
{
    if (!m_taskMgr)
        return;
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("未配置在线 API Key，无法抽取知识点（设置→在线 API）"), 5000);
        return;
    }
    QStringList targets;
    QStringList noSummary;
    for (const QString &p : m_courseList->paths()) {
        QString summary;
        qint64 size = 0, mtime = 0;
        if (!HistoryStore::instance().summaryTextFor(p, &summary, &size, &mtime)
            || summary.trimmed().isEmpty()) {
            if (!p.isEmpty())
                noSummary << p;
            continue;
        }
        if (KnowledgeStore::instance().countFor(p) == 0)
            targets << p;
    }
    if (targets.isEmpty()) {
        showStatusMessage(noSummary.isEmpty()
                              ? QStringLiteral("所有视频的知识点都已提取")
                              : QStringLiteral("没有可提取的视频（%1 个视频还没有内容总结，先在知识页「总览」生成）")
                                    .arg(noSummary.size()),
                          6000);
        return;
    }
    const int added = enqueueTasks(targets, TaskOp::Knowledge, QString(), true);
    showStatusMessage(QStringLiteral("已为 %1 个视频加入知识点抽取任务，完成后知识地图自动刷新")
                          .arg(added),
                      6000);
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

// 「生成导图」：对知识页下拉里选中的视频入队「生成思维导图」（空=回退当前播放视频）。
// 用户看的空态提示是针对选中视频的，点按钮生成的必须也是它——否则选 B 生成 A 的错位陷阱。
// 导图任务可重跑（总结/知识点更新后可再次生成），失败也可直接重试。
void MainWindow::enqueueMindMap(const QString &path)
{
    const QString target = !path.isEmpty() ? path : m_playerWidget->currentFilePath();
    if (target.isEmpty()) {
        showStatusMessage(QStringLiteral("请先选择或打开一个视频再生成思维导图"), 4000);
        return;
    }
    if (!aiClipAvailable()) {
        showStatusMessage(QStringLiteral("未配置在线 API Key，无法生成思维导图（设置→在线 API）"),
                          5000);
        return;
    }
    enqueueTasks({target}, TaskOp::MindMap, QString(), false, QFileInfo(target).fileName());
}

// 「放大」：非模态大窗内嵌同款知识地图页（Full 模式：内部下拉切 导图/术语网，复用同一 widget 类）。
// 懒创建 + WA_DeleteOnClose；打开时同步数据，之后随各 Store 的 changed 信号自动刷新。
void MainWindow::showMapDialog()
{
    if (!m_mapDialog) {
        m_mapDialog = new QDialog(this, Qt::Window);
        m_mapDialog->setAttribute(Qt::WA_DeleteOnClose);
        m_mapDialog->setWindowTitle(QStringLiteral("知识地图 — 知映"));
        auto *lay = new QVBoxLayout(m_mapDialog);
        lay->setContentsMargins(0, 0, 0, 0);
        m_mapDialogView = new KnowledgeMapWidget(m_mapDialog);
        m_mapDialogView->setEmbedMode(true);
        lay->addWidget(m_mapDialogView);
        // 与右栏页同款接线（跳转/补全提取/生成导图直接作用于主窗口状态）
        connect(m_mapDialogView, &KnowledgeMapWidget::jumpRequested, this,
                &MainWindow::handleKnowledgeJump);
        connect(m_mapDialogView, &KnowledgeMapWidget::backfillRequested, this,
                &MainWindow::enqueueKnowledgeBackfill);
        connect(m_mapDialogView, &KnowledgeMapWidget::generateMindMapRequested, this,
                &MainWindow::enqueueMindMap);
        connect(m_mapDialog, &QDialog::destroyed, this, [this]() {
            m_mapDialog = nullptr;
            m_mapDialogView = nullptr;
        });
    }
    refreshKnowledgeMap(); // 打开即铺最新数据（含视频下拉）
    m_mapDialogView->setCurrentVideo(m_playerWidget->currentFilePath());
    if (!m_mapDialog->isVisible())
        m_mapDialog->showMaximized();
    else
        m_mapDialog->raise();
}

// 「知识」独立窗口已被 AI 助手取代（openAssistant：左对话+右知识五视图）。
// 原 showKnowledgeWindow 删除；知识五视图实例（m_hub）与全部接线原样保留。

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
        showStatusMessage(QStringLiteral("未设置 Obsidian Vault 目录（设置 → 知识卡片）"), 5000);
        return;
    }
    const ObsidianExport::Result r = ObsidianExport::exportVideo(path);
    if (!r.errors.isEmpty()) {
        showStatusMessage(QStringLiteral("导出 Obsidian 失败：%1").arg(r.errors.first()), 6000);
        Logger::instance().warn(QStringLiteral("Obsidian 导出失败：%1 — %2")
                                    .arg(QFileInfo(path).fileName(), r.errors.join(QStringLiteral("；"))));
        return;
    }
    const QString msg = QStringLiteral("已同步到 Obsidian：新增 %1、更新 %2、清理 %3、未变 %4")
                            .arg(r.written)
                            .arg(r.updated)
                            .arg(r.removed)
                            .arg(r.skipped);
    showStatusMessage(msg, 6000);
    Logger::instance().info(
        QStringLiteral("Obsidian 导出（%1）：%2").arg(QFileInfo(path).fileName(), msg));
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
        // 状态标记决定动作：已保存已校对→直接叠加；已保存未校对/已识别未优化→叠加+补优化；
        // 未识别完整→叠加+续接
        m_subCoord->ensureCachedSubtitles(path);
        const bool hasCues = SubtitleStore::instance().hasCues(path);
        const bool recognized = SubtitleStore::instance().isRecognized(path);
        const bool complete = SubtitleStore::instance().isComplete(path);
        const bool polished = SubtitleStore::instance().isPolished(path);
        if (hasCues)
            m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
        if (!hasCues || !recognized)
            startSubtitleGeneration(path);
        else if ((!complete || !polished) && polishUsable())
            polishSubtitles(path); // 补跑优化（识别完毕未保存，或旧成稿从未校对）
        if (hasCues && complete)
            statusBar()->showMessage(polished ? QStringLiteral("字幕已保存，直接调用")
                                              : QStringLiteral("已加载字幕，正在补跑 AI 校对"),
                                     3000);
    } else {
        m_playerWidget->setSubtitleEnabled(false);
        m_liveSub->stop(); // 停止实时识别（已识别的字幕保留）
        statusBar()->showMessage(QStringLiteral("已关闭字幕叠加"), 3000);
    }
}

// 字幕状态机已迁至 SubtitleCoordinator：这里保留薄转发，既有的 UI 侧调用点不动
bool MainWindow::polishUsable() const
{
    return m_subCoord && m_subCoord->polishUsable();
}

void MainWindow::polishSubtitles(const QString &path)
{
    if (m_subCoord)
        m_subCoord->polishSubtitles(path);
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

    // 实时识别（队列里未完成的实时行会随之移除）与队列任务：
    // 排队的直接移除；总结/AI 类运行中的会停掉对应 LLM 进程；
    // 批量字幕/断点/静音运行中不可移除，其完成回调里的归属守卫会丢弃结果。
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
    ObsidianExport::purgeFiles(path); // 该视频导出到 Obsidian 的笔记与总览（须在删卡片前读导出清单）
    CardStore::instance().removeFor(path);        // 该视频的知识卡片+导出清单+OCR 缓存
    QDir(FrameGrabber::thumbDirFor(path)).removeRecursively(); // 断点帧缩略图缓存（磁盘）
    SilenceStore::instance().clearRanges(path);
    HistoryStore::instance().removeRecord(path); // 观看历史（续播位置/播放次数）
    AsrHelpers::removeCachedWav(path);           // 整片识别用的音频缓存
    m_playerWidget->removeDenoiseCopy(path);     // 音频降噪副本
    m_assistChain.remove(path); // 助手链式续跑（该视频不会有字幕完成事件了，防残留）

    // 最近播放菜单（QSettings 独立列表）
    if (m_recentPaths.removeAll(path) > 0) {
        QSettings settings;
        settings.setValue(QStringLiteral("recent/paths"), m_recentPaths);
        rebuildRecentMenu();
    }

    // 正在展示该视频的面板跟着清空
    if (m_summaryWidget->videoPath() == path)
        m_summaryWidget->setVideo(QString(), 0);
    m_docWidget->setVideo(QString());
    m_pointsPanel->setVideo(QString(), 0);
    if (m_subtitleEditor->videoPath() == path)
        m_subtitleEditor->setVideo(QString());

    // 当前正在播放该视频 → 清画面叠加
    if (path == m_playerWidget->currentFilePath()) {
        m_playerWidget->clearSubtitles();
        m_playerWidget->setClipMarkers({});
        m_playerWidget->setSilenceSkipEnabled(false);
        m_silencePanel->setAutoSkip(false);
        updateStatusBadge();
    }
    Logger::instance().info(QStringLiteral("已清理视频相关数据（字幕/断点/静音/历史/缓存）：%1")
                                .arg(name));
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
                           "字幕成稿、标签、静音分析、观看历史、最近播放及各类缓存。\n\n"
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
                           "（字幕成稿、标签、静音分析、观看历史及各类缓存）。\n\n"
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
    } else if (op == QStringLiteral("detect")) {
        runClipKeywords(path, QString());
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
    } else if (op == QStringLiteral("silence")) {
        startSilenceDetection(path);
    } else if (op == QStringLiteral("enhance")) {
        if (auto *act = action(QStringLiteral("toggle.enhance")))
            act->setChecked(true);
        showStatusMessage(QStringLiteral("已开启画质增强（作用于当前播放画面）"), 4000);
        Logger::instance().info(QStringLiteral("课程操作[enhance] 开启实时画质增强：%1")
                                    .arg(QFileInfo(path).fileName()));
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
        // 提问浮窗（对话）；标题条「知识」钮切换 合并（知识并入右侧）/拆分（回独立窗口）
        m_assistant = new AssistantDialog(this);
        connect(m_assistant, &AssistantDialog::knowledgeMergeRequested, this,
                &MainWindow::setKnowledgeMerged);
        connect(m_assistant, &AssistantDialog::userSubmitted, this,
                &MainWindow::handleAssistantUtterance);
        connect(m_assistant, &AssistantDialog::seekRequested, this,
                [this](qint64 ms) { m_playerWidget->seekToMs(ms); });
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
        // 「停止」：中止在途请求（意图解析/答疑/闲聊流式），代次守卫丢弃迟到回调
        connect(m_assistant, &AssistantDialog::stopRequested, this, [this] {
            ++m_assistChatGen;
            ++m_assistFrameGen; // 在途画面截取一并作废
            if (m_assistChatReply) {
                LlmUtils::cancelReply(m_assistChatReply);
                m_assistChatReply = nullptr;
            }
            if (m_agent && m_agent->busy())
                m_agent->cancel();
            if (m_assistQa && m_assistQa->busy())
                m_assistQa->stop();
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
    c.cardCount = CardStore::instance().countFor(path);
    c.pointCount = KnowledgeStore::instance().countFor(path);
    c.clipCount = ClipStore::instance().clips(path).size();
    MindMap::Node root;
    c.hasMindMap = MindMapStore::instance().get(path, &root);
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
        QStringLiteral("当前视频：%1 · 时长 %2 · %3 · 卡片 %4 · 知识点 %5 · 标签 %6%7")
            .arg(c.videoName.toHtmlEscaped(), clipHms(c.durationMs), sub,
                 QString::number(c.cardCount), QString::number(c.pointCount),
                 QString::number(c.clipCount),
                 c.hasSummary ? QStringLiteral(" · 有总结") : QString()));
}

// 队列任务完成 → 对话窗系统消息。针对知识类+字幕任务（降噪/断点/静音等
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
        text = ok ? QStringLiteral("自测题已生成，在知识文档「自测题」节（Obsidian 里答案可折叠）。")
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
    // 迟到的答疑不得给已移除的视频复活卡片（与 persistSubtitles 的守卫同语义：
    // 提问在途时视频被删，完成事件不允许重写其数据）
    if (!m_courseList->hasPath(path)) {
        Logger::instance().info(QStringLiteral("答疑卡跳过：视频已不在课程列表：%1")
                                    .arg(QFileInfo(path).fileName()));
        return;
    }
    KnowledgeCard qa;
    qa.path = path;
    qa.type = KnowledgeCard::Qa;
    qa.subType = QStringLiteral("question");
    qa.title = question.left(60);
    qa.summary = answer;
    qa.startMs = startMs;
    if (CardStore::instance().addCard(&qa) < 0)
        Logger::instance().warn(QStringLiteral("答疑卡写入失败"));
}

QString MainWindow::assistantCapabilityHtml() const
{
    QString html = QStringLiteral(
        "我可以帮你：<br>"
        "· <b>生成内容</b>：内容总结 / 知识点 / 知识卡片 / 思维导图 / 一键生成知识文档<br>"
        "· <b>维护</b>：新增/删除/改名知识点、删卡片（如「删掉第三张卡片」）<br>"
        "· <b>答疑</b>：就视频内容提问，回答带可点击的时间引用<br>"
        "· <b>检索与跳转</b>：搜索字幕（如「搜一下 二叉树」）、跳转播放（如「跳到 12:30」）<br>"
        "· <b>整理</b>：AI 自动标签（可指定关注点）、打开总览/知识文档/思维导图");
    if (aiClipAvailable())
        html += QStringLiteral("<br><br>试试直接说，例如：「帮我生成这节课的复习导图」");
    else
        html += QStringLiteral(
            "<br><br>生成与答疑类功能需要在线 API Key（设置 → 在线 API，GLM-4-Flash 免费注册即得）；"
            "跳转/搜索/打开知识中心等指令离线可用。");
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
        // 优先用模型给的回执；纯文本按时间戳链接化（跳转/搜索结果里可能带 [HH:MM:SS]）
        m_assistant->finishAgentMessage(
            true, cmd.reply.isEmpty() ? fallback : AssistantDialog::linkifyTimestamps(cmd.reply));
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
    if (action == QLatin1String("terms_graph")) {
        // 术语网已下线（2026-10-07 用户定案）：优雅回执并引导到知识文档
        if (!m_knowledgeMerged)
            showKnowledgeWindow(); // hub 在独立窗口：先打开再切页，否则用户看不到
        m_hub->showSubView(1);
        reply(QStringLiteral("术语网已下线：知识点与出处都在「知识文档」页里，已为你切过去。"));
        return;
    }
    if (action == QLatin1String("open_knowledge")) {
        if (cmd.view == QLatin1String("mindmap")) {
            showMapDialog();
            reply(QStringLiteral("已打开思维导图。"));
            return;
        }
        // summary / doc / cards / points / graph 全部归到 总览/知识文档 两页；
        // hub 在独立知识窗口（未合并）→ 先打开窗口，否则切页用户看不到
        if (!m_knowledgeMerged)
            showKnowledgeWindow();
        const bool toSummary = cmd.view == QLatin1String("summary");
        m_hub->showSubView(toSummary ? 0 : 1);
        reply(QStringLiteral("已切到「%1」页。").arg(toSummary ? QStringLiteral("总览")
                                                              : QStringLiteral("知识文档")));
        return;
    }
    if (action == QLatin1String("generate_doc")) {
        // 无 Key/材料齐全/缺标签等"未入队"情形如实回进对话，不虚承诺"完成后自动更新"
        const QString outcome = enqueueKnowledgeDoc(path);
        reply(outcome.isEmpty()
                  ? QStringLiteral("正在检查缺失的知识材料并按需生成，完成后「知识文档」页自动更新。")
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
        reply(QStringLiteral("正在出题，完成后在知识文档「自测题」节查看（对 Obsidian 导出同样有效）。"));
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
    if (action == QLatin1String("maintain")) {
        executeAssistantMaintain(cmd);
        updateAssistantVideoHeader(); // 维护改了卡片/知识点计数：即时刷新助手顶部状态行
        return;
    }

    // ---- 答疑（QaAgent 流式作答，答案落成答疑卡）----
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
        m_assistAskedMs = m_playerWidget->positionMs(); // 答疑卡时间戳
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
                m_assistant->finishAgentMessage(true, AssistantDialog::linkifyTimestamps(full));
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
        QStringLiteral("summary"),   QStringLiteral("knowledge_points"), QStringLiteral("cards"),
        QStringLiteral("mindmap"),   QStringLiteral("ai_clips"),
        QStringLiteral("quiz"),      QStringLiteral("keyframes")
    };
    if (!kCloudGen.contains(action)) {
        reply(assistantCapabilityHtml()); // 未知的动作名 → 能力清单兜底
        return;
    }
    if (!aiClipAvailable()) {
        fail(QStringLiteral("该功能需要在线 API Key（设置 → 在线 API，GLM-4-Flash 免费注册即得）。"));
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
    } else if (action == QLatin1String("knowledge_points")) {
        op = TaskOp::Knowledge;
    } else if (action == QLatin1String("cards")) {
        op = TaskOp::Cards;
        arg = AppSettings::cardsWithFrames() ? QStringLiteral("frames") : QString();
    } else if (action == QLatin1String("mindmap")) {
        op = TaskOp::MindMap;
    } else { // ai_clips
        op = TaskOp::AiClip;
        arg = cmd.guidance; // 关注点引导（空=自动按题目/知识点切分）
    }
    const int added = enqueueTasks({path}, op, arg, false, QFileInfo(path).fileName());
    if (added > 0)
        reply(QStringLiteral("已加入「%1」任务，完成后知识文档自动更新。")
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
    } else {
        if (!hasPoints)
            enqueueTasks({path}, TaskOp::Knowledge, QString(), true, QFileInfo(path).fileName());
        if (!hasMap)
            enqueueTasks({path}, TaskOp::MindMap, QString(), true, QFileInfo(path).fileName());
    }
    if (!hasCards) {
        missing << QStringLiteral("知识卡片");
        enqueueTasks({path}, TaskOp::Cards,
                     AppSettings::cardsWithFrames() ? QStringLiteral("frames") : QString(), true,
                     QFileInfo(path).fileName());
    }
    if (!hasPoints)
        missing << QStringLiteral("知识点");
    if (!hasMap)
        missing << QStringLiteral("思维导图");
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
void MainWindow::showPointsEditor()
{
    if (!m_pointsWindow) {
        m_pointsWindow = new QDialog(this, Qt::Window);
        m_pointsWindow->setWindowTitle(QStringLiteral("知识点管理 — 知映"));
        m_pointsWindow->resize(720, 560);
        const QByteArray geo =
            QSettings().value(QStringLiteral("knowledge/pointsWindowGeometry")).toByteArray();
        if (!geo.isEmpty())
            m_pointsWindow->restoreGeometry(geo);
        auto *lay = new QVBoxLayout(m_pointsWindow);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->addWidget(m_pointsPanel); // addWidget 自动改挂父级（原挂主窗口下隐藏）
        m_pointsPanel->show();
        connect(m_pointsWindow, &QDialog::finished, this, [this](int) {
            QSettings().setValue(QStringLiteral("knowledge/pointsWindowGeometry"),
                                 m_pointsWindow->saveGeometry());
        });
    }
    m_pointsPanel->setVideo(m_playerWidget->currentFilePath(), m_playerWidget->durationMs());
    if (!m_pointsWindow->isVisible())
        m_pointsWindow->show();
    else
        m_pointsWindow->raise();
    m_pointsWindow->activateWindow();
}

// 对话式知识维护（maintain 指令）：直接写 KnowledgeStore/CardStore，文档自动刷新。
// 仅云端路径可用（离线规则不解析维护语句）；找不到目标时回执说明，绝不猜。
void MainWindow::executeAssistantMaintain(const AgentCommand &cmd)
{
    const QString path = m_playerWidget->currentFilePath();
    const auto &p = cmd.params;
    const QString target = p.value(QStringLiteral("target")).toString().trimmed().toLower();
    const QString op = p.value(QStringLiteral("op")).toString().trimmed().toLower();
    const auto reply = [this, &cmd](const QString &msg) {
        m_assistant->finishAgentMessage(
            true, cmd.reply.isEmpty() ? msg : AssistantDialog::linkifyTimestamps(cmd.reply));
        m_assistant->setBusy(false, QString());
    };
    const auto fail = [this](const QString &msg) {
        m_assistant->finishAgentMessage(false, msg);
        m_assistant->setBusy(false, QString());
    };

    if (target == QLatin1String("point")) {
        if (op == QLatin1String("add")) {
            KnowledgePoint pt;
            pt.path = path;
            pt.term = p.value(QStringLiteral("term")).toString().trimmed();
            pt.snippet = p.value(QStringLiteral("snippet")).toString().trimmed();
            const qint64 t = AgentRules::parseTimeTextMs(
                p.value(QStringLiteral("time")).toString());
            pt.startMs = t >= 0 ? t : 0;
            pt.source = QStringLiteral("manual");
            const QString aliasText = p.value(QStringLiteral("aliases")).toString();
            for (const QString &a : aliasText.split(QRegularExpression(QStringLiteral("[/、,，;；]")),
                                                    Qt::SkipEmptyParts))
                pt.aliases << a.trimmed();
            if (pt.term.isEmpty()) {
                fail(QStringLiteral("请告诉我要新增的知识点名称，例如：「新增知识点：递归，出处 21:05」。"));
                return;
            }
            if (KnowledgeStore::instance().addPoint(&pt) < 0) {
                reply(QStringLiteral("知识点「%1」已存在，没有重复添加。").arg(pt.term.toHtmlEscaped()));
                return;
            }
            reply(QStringLiteral("已新增知识点「%1」%2。")
                      .arg(pt.term.toHtmlEscaped(),
                           pt.startMs > 0 ? QStringLiteral("（出处 %1）").arg(clipHms(pt.startMs))
                                          : QString()));
            return;
        }
        // delete / rename / 改出处：先按术语名（不区分大小写）找到条目
        const QString term = p.value(QStringLiteral("term")).toString().trimmed();
        const QVector<KnowledgePoint> points = KnowledgeStore::instance().pointsFor(path);
        const KnowledgePoint *hit = nullptr;
        for (const KnowledgePoint &pt : points) {
            if (pt.term.compare(term, Qt::CaseInsensitive) == 0) {
                hit = &pt;
                break;
            }
        }
        if (!hit) {
            reply(QStringLiteral("没有找到名为「%1」的知识点；可在「高级编辑」表里查看现有条目。")
                      .arg(term.toHtmlEscaped()));
            return;
        }
        if (op == QLatin1String("delete")) {
            KnowledgeStore::instance().removePoint(hit->id);
            reply(QStringLiteral("已删除知识点「%1」。").arg(hit->term.toHtmlEscaped()));
            return;
        }
        if (op == QLatin1String("rename")) {
            KnowledgePoint updated = *hit;
            updated.term = p.value(QStringLiteral("newTerm")).toString().trimmed();
            if (updated.term.isEmpty()) {
                fail(QStringLiteral("请告诉我要改成什么名字，例如：「把知识点'二叉树'改名为'二叉搜索树'」。"));
                return;
            }
            if (!KnowledgeStore::instance().updatePoint(updated)) {
                fail(QStringLiteral("改名失败：该视频已有同名的知识点。"));
                return;
            }
            reply(QStringLiteral("已把知识点「%1」改名为「%2」。")
                      .arg(hit->term.toHtmlEscaped(), updated.term.toHtmlEscaped()));
            return;
        }
        fail(QStringLiteral("暂不支持的知识点维护操作。"));
        return;
    }
    if (target == QLatin1String("card")) {
        if (op == QLatin1String("delete")) {
            const QVector<KnowledgeCard> cards = CardStore::instance().cardsFor(path);
            int idx = p.value(QStringLiteral("cardIndex")).toInt(); // 1 起序号
            const QString title = p.value(QStringLiteral("cardTitle")).toString().trimmed();
            const KnowledgeCard *hit = nullptr;
            for (const KnowledgeCard &c : cards) {
                if (idx > 0 && c.type != KnowledgeCard::Overview
                    && --idx == 0) { // 序号按文档里的展示顺序（非总览卡）
                    hit = &c;
                    break;
                }
            }
            if (!hit && !title.isEmpty()) {
                for (const KnowledgeCard &c : cards) {
                    if (c.title.contains(title, Qt::CaseInsensitive)) {
                        hit = &c;
                        break;
                    }
                }
            }
            if (!hit) {
                reply(QStringLiteral("没有找到对应的卡片（可按「第 N 张」或标题关键词告诉我）。"));
                return;
            }
            CardStore::instance().removeCard(hit->id);
            reply(QStringLiteral("已删除卡片「%1」。").arg(hit->title.toHtmlEscaped()));
            return;
        }
        fail(QStringLiteral("卡片的增改请用「生成/更新文档」重新生成（整批替换语义）。"));
        return;
    }
    fail(QStringLiteral("暂不支持的维护对象（目前支持知识点与卡片）。"));
}

// 「知识」：独立知识窗口（与助手窗口相互独立；无边框千问式，标题条互开）。
// 懒创建；关闭=隐藏不销毁（绑定视频/生成状态/各页内容保留），再次打开直接恢复。
void MainWindow::showKnowledgeWindow()
{
    // 若知识面板当前合并进助手窗口：先拆回独立窗口（hub 摘出、放入本窗布局）
    if (m_knowledgeMerged)
        setKnowledgeMerged(false);
    if (!m_knowledgeWindow) {
        m_knowledgeWindow = new QDialog(this, Qt::Window | Qt::FramelessWindowHint);
        m_knowledgeWindow->setWindowTitle(QStringLiteral("知识 — 知映"));
        m_knowledgeWindow->resize(760, 640);
        m_knowledgeWindow->setMinimumSize(560, 420);
        const QByteArray geo =
            QSettings().value(QStringLiteral("knowledge/windowGeometry2")).toByteArray();
        if (!geo.isEmpty())
            m_knowledgeWindow->restoreGeometry(geo);

        auto *rootLay = new QVBoxLayout(m_knowledgeWindow);
        rootLay->setContentsMargins(0, 0, 0, 0);
        rootLay->setSpacing(0);

        // 自绘标题条（拖动 / 打开助手 / 合并到助手 / 最小化 / 关闭）
        m_knowledgeTitleBar = new QWidget(m_knowledgeWindow);
        m_knowledgeTitleBar->setObjectName(QStringLiteral("assistantTitleBar")); // 复用助手标题条样式
        m_knowledgeTitleBar->setFixedHeight(34);
        m_knowledgeTitleBar->setStyleSheet(QStringLiteral(
            "#assistantTitleBar { background:#333333; border-bottom:1px solid #444444; }"));
        auto *tl = new QHBoxLayout(m_knowledgeTitleBar);
        tl->setContentsMargins(10, 0, 6, 0);
        tl->setSpacing(2);
        auto *title = new QLabel(QStringLiteral("知识 — 知映"), m_knowledgeTitleBar);
        title->setStyleSheet(QStringLiteral("color:#E6E6E6; font-weight:bold;"));
        title->setAttribute(Qt::WA_TransparentForMouseEvents);
        tl->addWidget(title);
        tl->addStretch(1);
        auto mkBtn = [&](const QString &text, const QString &tip) {
            auto *btn = new QToolButton(m_knowledgeTitleBar);
            btn->setText(text);
            btn->setToolTip(tip);
            btn->setAutoRaise(true);
            btn->setFocusPolicy(Qt::NoFocus);
            btn->setStyleSheet(QStringLiteral(
                "QToolButton { border:none; padding:2px 8px; color:#E6E6E6; }"
                "QToolButton:hover { background:#4A4A4A; border-radius:3px; }"));
            tl->addWidget(btn);
            return btn;
        };
        auto *askBtn = mkBtn(QStringLiteral("助手"), QStringLiteral("打开 AI 助手提问小窗（并列使用）"));
        connect(askBtn, &QToolButton::clicked, this, &MainWindow::openAssistant);
        auto *mergeBtn = mkBtn(QStringLiteral("合并到助手"),
                                QStringLiteral("把知识面板并入 AI 助手窗口右侧（本窗口收起）"));
        connect(mergeBtn, &QToolButton::clicked, this,
                [this] { setKnowledgeMerged(true); });
        auto *minBtn = mkBtn(QStringLiteral("—"), QStringLiteral("最小化"));
        connect(minBtn, &QToolButton::clicked, m_knowledgeWindow, &QWidget::showMinimized);
        auto *closeBtn = mkBtn(QStringLiteral("✕"), QStringLiteral("关闭"));
        connect(closeBtn, &QToolButton::clicked, m_knowledgeWindow, &QWidget::close);
        m_knowledgeTitleBar->installEventFilter(this); // 拖动移动

        rootLay->addWidget(m_knowledgeTitleBar);
        auto *bodyWrap = new QWidget(m_knowledgeWindow);
        m_knowledgeBodyLay = new QVBoxLayout(bodyWrap);
        m_knowledgeBodyLay->setContentsMargins(6, 6, 6, 6);
        m_knowledgeBodyLay->setSpacing(0);
        m_knowledgeBodyLay->addWidget(m_hub); // addWidget 自动改挂父级；m_hub 此前挂在主窗口下隐藏
        m_hub->show();
        rootLay->addWidget(bodyWrap, 1);

        // 右下角缩放柄
        m_knowledgeGrip = new QSizeGrip(m_knowledgeWindow);
        m_knowledgeGrip->setFixedSize(16, 16);
        connect(m_knowledgeWindow, &QDialog::finished, this, [this](int) {
            QSettings().setValue(QStringLiteral("knowledge/windowGeometry2"),
                                 m_knowledgeWindow->saveGeometry());
        });
        Logger::instance().info(QStringLiteral("知识窗口已打开（独立于助手窗口）"));
    } else {
        // 复用窗口：hub 可能刚从助手拆回（无父）→ 重新放回布局
        m_knowledgeBodyLay->addWidget(m_hub);
        m_hub->show();
    }
    if (m_knowledgeGrip)
        m_knowledgeGrip->move(m_knowledgeWindow->width() - 16, m_knowledgeWindow->height() - 16);
    if (!m_knowledgeWindow->isVisible())
        m_knowledgeWindow->show();
    else
        m_knowledgeWindow->raise();
    m_knowledgeWindow->activateWindow();
}

// 知识面板 合并/拆分 切换（助手标题条「知识」钮 / 知识窗口「合并到助手」钮共用）：
// merged=true → 面板从知识窗口摘出、挂进助手窗口右侧分栏（助手自动加宽、知识窗口收起）；
// false → 拆回独立知识窗口并显示。addWidget/removeWidget 换父；幂等守卫。
void MainWindow::setKnowledgeMerged(bool merged)
{
    if (merged == m_knowledgeMerged)
        return;
    if (merged) {
        if (!m_assistant)
            openAssistant(); // 确保助手浮窗存在并显示
        m_assistant->attachKnowledge(m_hub); // 换父进助手右侧挂载点
        if (m_knowledgeWindow)
            m_knowledgeWindow->hide(); // 并列形态的知识窗口收起
        m_knowledgeMerged = true;
        Logger::instance().info(QStringLiteral("知识面板：已合并到助手窗口"));
    } else {
        if (m_assistant)
            m_assistant->detachKnowledge(); // hub 摘出（无父）
        m_knowledgeMerged = false;
        showKnowledgeWindow(); // 放回知识窗口布局并显示（内部处理建窗/复挂）
        Logger::instance().info(QStringLiteral("知识面板：已拆分回独立知识窗口"));
    }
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
    const auto finishPlain = [this, &answer]() {
        m_assistant->finishAgentMessage(true, AssistantDialog::linkifyTimestamps(answer));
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
    QtConcurrent::run([self, gen, video, ff, msList, dir, durMs, answer]() {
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
            [self, gen, answer, frames]() {
                if (gen != self->m_assistFrameGen || !self->m_assistant)
                    return;
                self->m_assistant->finishAgentMessage(true, qaAnswerHtmlWithFrames(answer, frames));
                self->m_assistant->setBusy(false, QString());
            },
            Qt::QueuedConnection);
    });
}
