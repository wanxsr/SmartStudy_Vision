#include "mainwindow.h"

#include "clipdetector.h"
#include "clipstore.h"
#include "clipwidgets.h"
#include "courselistview.h"
#include "livesubtitlecontroller.h"
#include "logger.h"
#include "processregistry.h"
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
#include "llmutils.h"
#include "settingsdialog.h"
#include "summarygenerator.h"
#include "textpolisher.h"
#include "theme.h"
#include "videoPlayerWidget.h"
#include "videosummarywidget.h"
#include "whisperengine.h"

#include <QCloseEvent>
#include <QDir>
#include <QAction>
#include <QActionGroup>
#include <QSettings>
#include <QApplication>
#include <QColor>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPair>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QStatusBar>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

// 内存没有字幕时尝试从磁盘缓存装载（视频文件未变才采纳，命中后写入内存并带上模型标记）。
// 识别/校对/编辑是内存优先，这里作为“重启后再次播放直接调用”的补给线。
bool ensureCachedSubtitles(const QString &path)
{
    if (path.isEmpty() || SubtitleStore::instance().hasCues(path))
        return true;
    QVector<Subtitle::Cue> cues;
    QString model;
    if (!SubtitleCache::tryLoad(path, &cues, &model) || cues.isEmpty())
        return false;
    SubtitleStore::instance().setSubtitleModel(path, model);
    SubtitleStore::instance().setCues(path, cues);
    Logger::instance().info(QStringLiteral("已从缓存装载字幕：%1（%2 条，模型 %3）")
                                .arg(QFileInfo(path).fileName())
                                .arg(cues.size())
                                .arg(model.isEmpty() ? QStringLiteral("未知") : model));
    return true;
}

} // namespace

// 把当前内存字幕 + 模型固化到磁盘（识别/校对/编辑完成等“定型”时刻调用）。
// 仅课程列表内的视频才写：已移除的视频不允许被迟到的完成事件“复活”出缓存。
void MainWindow::persistSubtitles(const QString &path)
{
    if (path.isEmpty() || !m_courseList->hasPath(path))
        return;
    if (!SubtitleStore::instance().hasCues(path))
        return;
    SubtitleCache::write(path, SubtitleStore::instance().cues(path),
                         SubtitleStore::instance().subtitleModel(path));
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("SmartStudy Vision — 智能学习视频"));
    resize(1280, 820);
    setMinimumSize(1024, 700);

    qApp->setStyleSheet(Theme::appStylesheet());

    setupCentralLayout();
    buildMenus();
    buildToolBar();
    buildStatusBar();
    wireLogger();
    wireActions();
    wireCourseSignals();
    wireSubtitleSignals();
    wireClipSignals();
    wireSilenceSignals();
    wireTaskSignals();
    rebuildRecentMenu();

    // 观看历史：播放位置节流落盘（1s），退出前再 flush 一次
    m_historySaveTimer = new QTimer(this);
    m_historySaveTimer->setInterval(1000);
    connect(m_historySaveTimer, &QTimer::timeout, this, &MainWindow::onHistorySaveTick);
    m_historySaveTimer->start();

    // 打开即恢复历史：把曾经播放过的视频直接铺进课程列表（缺失文件会列在列表里，双击时提示清除）
    restoreHistoryCourses();

    Logger::instance().info(QStringLiteral("程序已启动 — SmartStudy Vision"));
}

MainWindow::~MainWindow() = default;

// 用户在识别/导出进行中关窗时，QProcess 的子进程不会随父进程退出，
// 这里统一补杀注册过的 ffmpeg/whisper-cli 等外部进程，避免孤儿进程占用 CPU
void MainWindow::closeEvent(QCloseEvent *event)
{
    // 先停节流 timer，避免销毁期间再触发访问半析构的播放器
    if (m_historySaveTimer)
        m_historySaveTimer->stop();
    // 必须先落盘再 stop：QMediaPlayer::stop() 会把位置重置为 0
    flushHistory();
    // 提前停播放并带超时等后端安静，规避“seek 进行中销毁播放器”的退出死锁
    if (m_playerWidget)
        m_playerWidget->shutdownPlayback();
    // 归还数据库连接给 Qt，避免退出清理阶段挂起
    HistoryStore::instance().shutdown();
    // 杀掉校对中/待校对的 llama 进程与排队块（进程不在 ProcessRegistry 里，须显式停）
    if (m_polisher)
        m_polisher->stop();
    // 任务队列收尾：中止内容总结中/排队的 llama，标记剩余任务取消
    if (m_taskMgr)
        m_taskMgr->stopAll();
    ProcessRegistry::killAll();
    QMainWindow::closeEvent(event);
}

void MainWindow::showStatusMessage(const QString &message, int timeoutMs)
{
    statusBar()->showMessage(message, timeoutMs);
}

QWidget *MainWindow::makePlaceholder(const QString &objectName, const QString &text) const
{
    auto *widget = new QWidget;
    widget->setObjectName(objectName);
    auto *layout = new QVBoxLayout(widget);
    auto *label = new QLabel(text, widget);
    label->setObjectName(QStringLiteral("placeholderTitle"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
    return widget;
}

void MainWindow::setupCentralLayout()
{
    auto *central = new QWidget(this);
    auto *rootLayout = new QVBoxLayout(central);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // 批量任务管理器：跨面板共享同一队列（GUI 线程调度，重活走后台线程）
    m_taskMgr = new TaskManager(this);

    // 实时字幕控制器：B 站式"边看边出"——锚定播放头滚动识别，跳转即重锚
    m_liveSub = new LiveSubtitleController(this);
    m_liveSub->setPositionProvider(
        [this]() { return m_playerWidget ? m_playerWidget->positionMs() : qint64(0); });

    // 主区域：上部横向分割（左视频 + 右面板），下部底部标签区
    m_verticalSplit = new QSplitter(Qt::Vertical, central);
    m_verticalSplit->setChildrenCollapsible(false);
    rootLayout->addWidget(m_verticalSplit, 1);

    m_horizontalSplit = new QSplitter(Qt::Horizontal, m_verticalSplit);
    m_horizontalSplit->setChildrenCollapsible(false);

    // 左列：真实播放引擎（Qt Multimedia）
    m_playerWidget = new VideoPlayerWidget(m_horizontalSplit);
    m_videoArea = m_playerWidget;
    m_videoArea->setObjectName(QStringLiteral("videoSurface"));
    m_videoArea->setMinimumWidth(320);

    // 右列：面板（课程列表 / 断点标签 / 内容总结）
    m_rightTabs = new QTabWidget(m_horizontalSplit);
    m_rightTabs->setMinimumWidth(280);
    m_courseList = new CourseListView(m_rightTabs);
    m_rightTabs->addTab(m_courseList, QStringLiteral("课程列表"));
    m_clipPanel = new ClipListPanel(m_rightTabs);
    m_rightTabs->addTab(m_clipPanel, QStringLiteral("断点标签"));
    // 「内容总结」：本地 LLM 就绪后点「生成总结」产出结构化笔记（时间戳可跳转）
    m_summaryWidget = new VideoSummaryWidget(m_rightTabs);
    m_rightTabs->addTab(m_summaryWidget, QStringLiteral("内容总结"));

    m_horizontalSplit->addWidget(m_videoArea);
    m_horizontalSplit->addWidget(m_rightTabs);
    m_horizontalSplit->setStretchFactor(0, 70);
    m_horizontalSplit->setStretchFactor(1, 30);

    // 底部标签区：字幕编辑 / 断点管理 / 静音分析 / 任务队列 / 日志
    m_bottomTabs = new QTabWidget(m_verticalSplit);
    m_bottomTabs->setMinimumHeight(150);
    m_subtitleEditor = new SubtitleEditorWidget(m_bottomTabs);
    m_bottomTabs->addTab(m_subtitleEditor, QStringLiteral("字幕编辑"));
    m_clipMgr = new ClipManagerWidget(m_bottomTabs);
    m_bottomTabs->addTab(m_clipMgr, QStringLiteral("断点管理"));
    // 任务队列：组队/启停/删除均在此（原右栏面板搬到底部，取代旧「任务详情」）
    m_taskQueuePanel = new TaskQueuePanel(m_taskMgr, m_bottomTabs);
    m_bottomTabs->addTab(m_taskQueuePanel, QStringLiteral("任务队列"));
    m_bottomTabs->addTab(makePlaceholder(QStringLiteral("pageLog"), QStringLiteral("日志视图\n（构建中）")), QStringLiteral("日志"));

    // 日志视图（立即可用）
    auto *logWidget = m_bottomTabs->widget(3);
    delete logWidget;
    logWidget = new QWidget;
    logWidget->setObjectName(QStringLiteral("pageLog"));
    auto *logLayout = new QVBoxLayout(logWidget);
    logLayout->setContentsMargins(6, 6, 6, 6);
    m_logEdit = new QPlainTextEdit(logWidget);
    m_logEdit->setObjectName(QStringLiteral("logEdit"));
    m_logEdit->setReadOnly(true);
    m_logEdit->setMaximumBlockCount(8000);
    auto *logButtonRow = new QHBoxLayout;
    auto *exportBtn = new QPushButton(QStringLiteral("导出日志"), logWidget);
    auto *clearBtn = new QPushButton(QStringLiteral("清空"), logWidget);
    logButtonRow->addStretch();
    logButtonRow->addWidget(exportBtn);
    logButtonRow->addWidget(clearBtn);
    logLayout->addWidget(m_logEdit, 1);
    logLayout->addLayout(logButtonRow);
    m_bottomTabs->removeTab(3);
    m_bottomTabs->insertTab(3, logWidget, QStringLiteral("日志"));

    // 静音分析面板（放在“断点管理”之后）
    m_silencePanel = new SilencePanelWidget(m_bottomTabs);
    m_bottomTabs->addTab(m_silencePanel, QStringLiteral("静音分析"));
    const int si = m_bottomTabs->indexOf(m_silencePanel);
    if (si >= 0) {
        m_bottomTabs->removeTab(si);
        m_bottomTabs->insertTab(2, m_silencePanel, QStringLiteral("静音分析"));
    }

    connect(exportBtn, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("导出日志"), QStringLiteral("smartstudy.log"),
            QStringLiteral("日志文件 (*.log)"));
        if (path.isEmpty())
            return;
        QFile file(path);
        if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            file.write(Logger::instance().buffer().toUtf8());
            file.write("\n");
            Logger::instance().info(QStringLiteral("日志已导出：%1").arg(path));
            showStatusMessage(QStringLiteral("日志已导出"));
        } else {
            Logger::instance().error(QStringLiteral("导出日志失败：%1").arg(path));
        }
    });
    connect(clearBtn, &QPushButton::clicked, this, [this]() {
        Logger::instance().clear();
        m_logEdit->clear();
    });

    m_verticalSplit->addWidget(m_horizontalSplit);
    m_verticalSplit->addWidget(m_bottomTabs);
    m_verticalSplit->setStretchFactor(0, 1);
    m_verticalSplit->setStretchFactor(1, 0);
    m_verticalSplit->setCollapsible(1, false);

    // 标签条不出现“‹ ›”翻页箭头：空间不足时让标签均分铺满而非折叠成滚动钮
    m_rightTabs->tabBar()->setUsesScrollButtons(false);
    m_rightTabs->tabBar()->setExpanding(true);
    m_bottomTabs->tabBar()->setUsesScrollButtons(false);
    m_bottomTabs->tabBar()->setExpanding(true);

    setCentralWidget(central);

    // 窗口显示后按“上部占主 / 底部 200px”分配高度
    QTimer::singleShot(0, this, [this]() {
        const int h = m_verticalSplit->height();
        if (h > 0) {
            const int top = qMax(200, h - 220);
            m_verticalSplit->setSizes({top, h - top});
        }
    });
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
    registerAction(QStringLiteral("play.prevClip"),
                   playMenu->addAction(QStringLiteral("上一断点"), QKeySequence(QStringLiteral("Ctrl+Left")), this, []() {
                       Logger::instance().info(QStringLiteral("上一断点（M4 实现）"));
                   }));
    registerAction(QStringLiteral("play.nextClip"),
                   playMenu->addAction(QStringLiteral("下一断点"), QKeySequence(QStringLiteral("Ctrl+Right")), this, []() {
                       Logger::instance().info(QStringLiteral("下一断点（M4 实现）"));
                   }));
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
    registerAction(QStringLiteral("tool.detect"), toolMenu->addAction(QStringLiteral("检测断点")));
    registerAction(QStringLiteral("tool.silence"), toolMenu->addAction(QStringLiteral("静音分析")));

    // ---- 设置 ----
    auto *settingsMenu = menuBar()->addMenu(QStringLiteral("设置(&S)"));
    registerAction(QStringLiteral("settings.models"),
                   settingsMenu->addAction(QStringLiteral("模型与处理参数")));
    registerAction(QStringLiteral("settings.subtitle"),
                   settingsMenu->addAction(QStringLiteral("字体")));
    registerAction(QStringLiteral("settings.silence"),
                   settingsMenu->addAction(QStringLiteral("静音检测")));
    registerAction(QStringLiteral("settings.api"),
                   settingsMenu->addAction(QStringLiteral("在线 API")));
    registerAction(QStringLiteral("settings.shortcuts"),
                   settingsMenu->addAction(QStringLiteral("快捷键")));

    // ---- 帮助 ----
    auto *helpMenu = menuBar()->addMenu(QStringLiteral("帮助(&H)"));
    registerAction(QStringLiteral("help.usage"),
                   helpMenu->addAction(QStringLiteral("使用说明"), QKeySequence(Qt::Key_F1)));
    auto *aboutAct = helpMenu->addAction(QStringLiteral("关于"), this, [this]() {
        QMessageBox::about(
            this, QStringLiteral("关于 SmartStudy Vision"),
            QStringLiteral("<h3>SmartStudy Vision</h3>"
                           "<p>版本 0.1（开发中）</p>"
                           "<p>智能学习视频分析与复习工具：字幕生成 · 断点导航 · 画质增强 · 静音跳过</p>"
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
    addToggle(QStringLiteral("toggle.smartSilence"), QStringLiteral("智能去静音"));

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

void MainWindow::appendLogLine(int level, const QString &timestamp, const QString &message)
{
    QColor color;
    switch (level) {
    case LogLevel::Error:
        color = QColor(QStringLiteral("#FF6B6B"));
        break;
    case LogLevel::Warning:
        color = QColor(QStringLiteral("#FFD479"));
        break;
    case LogLevel::Debug:
        color = QColor(QStringLiteral("#9E9E9E"));
        break;
    default:
        color = QColor(QStringLiteral("#D8D8D8"));
        break;
    }
    QTextCursor cursor(m_logEdit->document());
    cursor.movePosition(QTextCursor::End);
    QTextCharFormat fmt;
    fmt.setForeground(color);
    cursor.insertText(QStringLiteral("[%1] [%2] %3\n").arg(timestamp, Logger::levelName(level), message), fmt);
    m_logEdit->verticalScrollBar()->setValue(m_logEdit->verticalScrollBar()->maximum());
}

void MainWindow::wireLogger()
{
    connect(&Logger::instance(), &Logger::messageLogged, this,
            [this](int level, const QString &ts, const QString &msg) {
                appendLogLine(level, ts, msg);
            });
}

void MainWindow::wireActions()
{
    connect(action(QStringLiteral("file.open")), &QAction::triggered, this,
            [this]() { chooseOpenVideo(); });
    connect(action(QStringLiteral("file.export")), &QAction::triggered, this,
            &MainWindow::exportVideo);
    connect(action(QStringLiteral("settings.models")), &QAction::triggered, this,
            [this]() { openSettings(0); });
    connect(action(QStringLiteral("settings.subtitle")), &QAction::triggered, this,
            [this]() { openSettings(1); });
    connect(action(QStringLiteral("settings.silence")), &QAction::triggered, this,
            [this]() { openSettings(2); });
    connect(action(QStringLiteral("settings.api")), &QAction::triggered, this,
            [this]() { openSettings(3); });
    connect(action(QStringLiteral("settings.shortcuts")), &QAction::triggered, this,
            [this]() { openSettings(4); });
    connect(action(QStringLiteral("help.usage")), &QAction::triggered, this,
            &MainWindow::openHelp);
    connect(action(QStringLiteral("play.toggle")), &QAction::triggered, this,
            [this]() { m_playerWidget->togglePlayPause(); });
}

void MainWindow::wireCourseSignals()
{
    connect(m_courseList, &CourseListView::fileActivated, this,
            &MainWindow::openMediaPath);
    connect(m_courseList, &CourseListView::actionRequested, this,
            &MainWindow::handleCourseAction);

    connect(m_playerWidget, &VideoPlayerWidget::statusMessage, this,
            [this](const QString &msg) { statusBar()->showMessage(msg, 6000); });
    connect(m_playerWidget, &VideoPlayerWidget::mediaLoaded, this,
            [this](const QString &path, qint64 ms) {
                statusBar()->showMessage(QStringLiteral("媒体已加载，时长 %1 秒")
                                             .arg(ms / 1000), 5000);
                Logger::instance().info(QStringLiteral("媒体加载完成：%1").arg(path));
                // 续播：仅在本次主动打开、且路径匹配时消费清理一次
                // （降噪换源或上一个视频的迟到 mediaLoaded 不会误清新的 pending）
                if (path == m_pendingResumePath) {
                    if (m_pendingResumePos > 5000) {
                        m_playerWidget->seekToMs(m_pendingResumePos);
                        const qint64 s = m_pendingResumePos / 1000;
                        statusBar()->showMessage(
                            QStringLiteral("已续播至 %1:%2:%3")
                                .arg(s / 3600, 2, 10, QLatin1Char('0'))
                                .arg((s % 3600) / 60, 2, 10, QLatin1Char('0'))
                                .arg(s % 60, 2, 10, QLatin1Char('0')),
                            5000);
                        Logger::instance().info(QStringLiteral("续播：%1 → %2ms").arg(path).arg(m_pendingResumePos));
                    }
                    m_pendingResumePath.clear();
                    m_pendingResumePos = 0;
                }
            });
    connect(m_playerWidget, &VideoPlayerWidget::fullscreenChanged, this,
            [](bool on) {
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

void MainWindow::openMediaPath(const QString &path)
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
    if (m_playerWidget->openMedia(path)) {
        addToRecentList(path);
        // 观看历史：记一次打开，设置续播目标（mediaLoaded 拿到时长后消费，立即跳转）
        HistoryStore::instance().noteOpened(path);
        m_pendingResumePath = path;
        m_pendingResumePos = HistoryStore::instance().recordFor(path).lastPositionMs;
        refreshCoursePlayedMark(path);
        statusBar()->showMessage(QStringLiteral("正在播放：%1").arg(QFileInfo(path).fileName()), 4000);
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
    connect(m_subtitleEditor, &SubtitleEditorWidget::highlightChanged, this,
            [this](const QColor &, bool on) {
                // 关键词颜色统一由「设置→字体」控制
                m_playerWidget->setSubtitleHighlight(on, AppSettings::subtitleKeywordColor());
            });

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
    });
    connect(m_liveSub, &LiveSubtitleController::stateChanged, this,
            [this](const QString &info) {
                if (info.isEmpty()) {
                    // 停止（关闭字幕/切走视频）：该行还停在“处理中”未完成就移除；
                    // 已识别完整的保留为完成行，由「清空已完成」清除
                    if (m_taskMgr && !m_liveTaskPath.isEmpty()) {
                        const int lid = m_taskMgr->liveTaskId(m_liveTaskPath);
                        if (lid >= 0 && m_taskMgr->stateOf(lid) == TaskState::running())
                            m_taskMgr->removeTasks({lid});
                    }
                    m_liveTaskPath.clear();
                    return;
                }
                statusBar()->showMessage(info, 4000);
                if (m_taskMgr && !m_liveTaskPath.isEmpty()) {
                    const int lid = m_taskMgr->liveTaskId(m_liveTaskPath);
                    if (lid >= 0)
                        m_taskMgr->updateTask(lid, TaskState::running(),
                                              info + QStringLiteral("（实时识别）"));
                }
            });
    // 实时字幕识别完整 → 队列行记“完成”；并唤醒正在等“字幕完整”的内容总结任务
    connect(m_liveSub, &LiveSubtitleController::recognitionComplete, this,
            [this](const QString &path) {
                if (m_taskMgr) {
                    const int lid = m_taskMgr->liveTaskId(path);
                    if (lid >= 0)
                        m_taskMgr->updateTask(lid, TaskState::ok(),
                                              QStringLiteral("已识别完整"));
                }
                persistSubtitles(path); // 整片识别完毕 → 固化成稿到磁盘
                if (m_taskMgr)
                    m_taskMgr->start(); // 重新调度：被字幕卡住的总结任务此时可运行
            });
    // LLM 字幕校对：整片识别完毕后对全片字幕分块后台修错（原位替换文本，不动时间轴）。
    // 实时识别与任务队列两个"识别完毕"时机都汇到 polishSubtitles。
    m_polisher = new TextPolisher(this);
    connect(m_liveSub, &LiveSubtitleController::recognitionComplete, this,
            &MainWindow::polishSubtitles);
    connect(m_polisher, &TextPolisher::polished, this, [this](const QString &path) {
        Logger::instance().info(QStringLiteral("AI 校对完成：%1")
                                    .arg(QFileInfo(path).fileName()));
        persistSubtitles(path); // 校对修订后的字幕即时固化（重启后调用的是优化版）
    });
    // 切换视频：自动识别开着且字幕显示、新视频无字幕 → 从 0 开始实时识别；字幕关着则停掉。
    // “自动识别字幕”关闭时打开无字幕视频不再自动起识别（手动入口不受影响）
    connect(m_playerWidget, &VideoPlayerWidget::mediaLoaded, this,
            [this](const QString &path, qint64 dur) {
                if (path.isEmpty())
                    return;
                m_summaryWidget->setVideo(path, dur);
                // 磁盘已有该视频的成稿字幕 → 先装载，装载后下方不再触发重新识别
                ensureCachedSubtitles(path);
                if (AppSettings::autoRecognizeSubtitles() && m_playerWidget->subtitleEnabled()
                    && !SubtitleStore::instance().hasCues(path)) {
                    // 打模型标记：识别完整固化缓存时带上真实引擎 id，供下次“模型一致”比对
                    SubtitleStore::instance().setSubtitleModel(path, resolveAsrEngineId());
                    m_liveSub->startFor(path, 0, dur);
                    ensureLiveSubtitleTask();
                } else if (!m_playerWidget->subtitleEnabled()) {
                    m_liveSub->stop();
                }
            });

    // 内容总结：点「生成总结」→ 入任务队列（等该视频字幕识别完整后执行，保证覆盖全片）
    connect(m_summaryWidget, &VideoSummaryWidget::generateRequested, this,
            [this](const QString &path) {
                if (path.isEmpty() || !m_taskMgr)
                    return;
                m_taskMgr->addTasks({path}, TaskOp::Summary);
                m_summaryWidget->setGenerating(true, QStringLiteral("排队中…"));
                if (const int qi = m_bottomTabs->indexOf(m_taskQueuePanel); qi >= 0)
                    m_bottomTabs->setCurrentIndex(qi); // 切到任务队列页，直观看到执行进度
            });
    // 内容总结里的时间戳点击 → 播放器跳转
    connect(m_summaryWidget, &VideoSummaryWidget::seekRequested, this,
            [this](qint64 ms) { m_playerWidget->seekToMs(ms); });

    // 应用已保存的字幕文字颜色/字号/高亮色
    applySubtitleSettings();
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
    connect(action(QStringLiteral("toggle.denoise")), &QAction::toggled, this, [this](bool on) {
        m_playerWidget->setDenoiseEnabled(on);
        updateStatusBadge();
    });
    connect(action(QStringLiteral("toggle.smartSilence")), &QAction::toggled, this,
            [this](bool on) {
                m_silencePanel->setAutoSkip(on);
                onSilenceSkipToggle(on);
            });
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
    connect(m_taskQueuePanel, &TaskQueuePanel::addSelectedRequested, this,
            &MainWindow::enqueueCourseSelection);
    connect(m_taskQueuePanel, &TaskQueuePanel::addCurrentRequested, this,
            &MainWindow::enqueueCurrentVideo);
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
                && (t.state == TaskState::queued() || t.state == TaskState::running())) {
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
                if (t.state == TaskState::queued() || t.state == TaskState::running())
                    m_summaryWidget->setGenerating(true, t.info);
                else
                    m_summaryWidget->setGenerating(false, QString());
            }
            break;
        }
    });
}

bool MainWindow::hasActiveTaskFor(const QString &path) const
{
    if (path.isEmpty() || !m_taskMgr)
        return false;
    for (const TaskItem &t : m_taskMgr->tasks()) {
        // 实时字幕监视行、内容总结、AI断点识别/AI打关键词（只读型操作）不参与播放互斥
        if (t.live || t.op == TaskOp::Summary || t.op == TaskOp::AiDetect
            || t.op == TaskOp::ClipLabel)
            continue;
        if (t.path == path
            && (t.state == TaskState::queued() || t.state == TaskState::running()))
            return true;
    }
    return false;
}

void MainWindow::ensureLiveSubtitleTask()
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty() || !m_taskMgr || !m_liveSub || !m_liveSub->isActiveFor(path))
        return;
    if (m_taskMgr->liveTaskId(path) < 0) {
        m_taskMgr->addLiveTask(path, QStringLiteral("实时字幕识别中"));
        m_liveTaskPath = path;
    }
}

void MainWindow::enqueueCourseSelection(TaskOp op)
{
    const QStringList sel = m_courseList->selectedPaths();
    if (sel.isEmpty()) {
        showStatusMessage(QStringLiteral("请先在课程列表中多选要处理的视频"), 5000);
        Logger::instance().warn(QStringLiteral("批量入队失败：未选择任何课程"));
        return;
    }
    // 队列不处理正在播放的视频：从所选里剔除当前片
    const QString cur = m_playerWidget->currentFilePath();
    QStringList toAdd;
    for (const QString &p : sel)
        if (p != cur)
            toAdd << p;
    if (toAdd.isEmpty()) {
        showStatusMessage(QStringLiteral("所选视频正在播放中，不进入任务队列"), 5000);
        return;
    }
    if (toAdd.size() < sel.size())
        showStatusMessage(QStringLiteral("正在播放的视频已跳过（不进任务队列），其余已加入队列"), 5000);
    m_taskMgr->addTasks(toAdd, op);
    if (const int qi = m_bottomTabs->indexOf(m_taskQueuePanel); qi >= 0)
        m_bottomTabs->setCurrentIndex(qi); // 切到任务队列页
}

void MainWindow::enqueueCurrentVideo(TaskOp op)
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("当前没有打开的播放视频"), 5000);
        return;
    }
    // 队列不处理正在播放的视频：生成字幕改走实时识别；断点/静音引导到对应单视频入口
    if (op == TaskOp::Subtitle) {
        startSubtitleGeneration(path);
        return;
    }
    showStatusMessage(
        QStringLiteral("正在播放的视频不进任务队列：检测断点/分析静音请在底部对应面板对当前视频执行"),
        6000);
    Logger::instance().info(QStringLiteral("已阻止当前播放视频入队（%1）：队列只处理非当前视频")
                                .arg(QFileInfo(path).fileName()));
}

void MainWindow::onBatchTaskCompleted(int id, const QString &path, TaskOp op, bool ok,
                                      const QString &message, const QString &resultText)
{
    Q_UNUSED(id);
    const QString name = QFileInfo(path).fileName();
    if (op == TaskOp::Summary) {
        // 内容总结结果回填（可能已切走视频：path 对上才渲染，否则仅恢复按钮）
        const bool isTarget = path == m_summaryWidget->videoPath();
        if (ok && isTarget)
            m_summaryWidget->presentResult(resultText);
        else if (!ok && isTarget)
            m_summaryWidget->presentError(message);
        else
            m_summaryWidget->setGenerating(false, QString());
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
    // 字幕/断点/静音写的是各自的存储；若是当前播放的视频，字幕还需手动同步到视图
    const bool isCurrent = path == m_playerWidget->currentFilePath();
    if (op == TaskOp::Subtitle && isCurrent)
        syncSubtitlesFor(path);
    // 后台整片字幕生成完成 = "识别完毕" → 触发整片 LLM 校对（当前片走实时识别完成那条）；
    // 同时在识别完成时就固化成稿（校对完成后会再次固化修订版）。
    // 已从课程移除的视频：结果整体丢弃，不让迟到的任务“复活”任何数据。
    if (ok && op == TaskOp::Subtitle) {
        if (m_courseList->hasPath(path))
            persistSubtitles(path);
        else
            SubtitleStore::instance().removeCues(path);
        if (!isCurrent)
            polishSubtitles(path); // 内部有课程归属守卫
    }
    // 自动补标签：批量"检测断点(段落)"完成后，场景断点自动跑一遍 AI 打主题标签
    if (ok && op == TaskOp::Clip && aiLabelAvailable())
        m_taskMgr->addTasks({path}, TaskOp::ClipLabel);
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
    dlg.exec();
}

void MainWindow::openSettings(int page)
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
    connect(&dlg, &SettingsDialog::settingsApplied, this, [this]() {
        // 新设置(字幕颜色/字号/高亮、静音阈值等)立即生效
        applySubtitleSettings();
        showStatusMessage(QStringLiteral("设置已保存"), 4000);
        Logger::instance().info(QStringLiteral("设置已更新"));
    });
    dlg.selectTab(page);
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
    if (m_silenceBusy) {
        showStatusMessage(QStringLiteral("已有静音分析任务进行中"));
        return;
    }
    const QString ff = SilenceDetector::findFfmpeg();
    if (ff.isEmpty()) {
        showStatusMessage(QStringLiteral("未找到 ffmpeg，请在设置中配置 ffmpeg 路径"), 6000);
        Logger::instance().error(QStringLiteral("静音分析需要 ffmpeg，但未找到"));
        return;
    }
    if (!m_silenceDetector) {
        m_silenceDetector = new SilenceDetector(this);
        connect(m_silenceDetector, &SilenceDetector::finished, this,
                &MainWindow::onSilenceDetectionFinished);
    }
    m_silenceBusy = true;
    m_silencePanel->setAnalyzing(true);
    Logger::instance().info(QStringLiteral("开始静音分析：%1").arg(QFileInfo(path).fileName()));
    statusBar()->showMessage(QStringLiteral("正在分析静音段…"), 0);
    m_silenceDetector->start(path, ff);
    updateStatusBadge();
}

void MainWindow::onSilenceDetectionFinished(const QString &path,
                                            const QVector<SilenceRange> &ranges,
                                            bool cancelled, const QString &error)
{
    m_silenceBusy = false;
    m_silencePanel->setAnalyzing(false);
    updateStatusBadge();

    if (cancelled) {
        if (m_autoSkipPending) {
            m_autoSkipPending = false;
            revertSmartSilenceToggle();
        }
        showStatusMessage(QStringLiteral("静音分析已取消"));
        return;
    }
    if (!error.isEmpty()) {
        if (m_autoSkipPending) {
            m_autoSkipPending = false;
            revertSmartSilenceToggle();
        }
        showStatusMessage(QStringLiteral("静音分析失败：%1").arg(error), 6000);
        Logger::instance().error(QStringLiteral("静音分析失败：%1").arg(error));
        return;
    }
    SilenceStore::instance().setRanges(path, ranges);
    qint64 total = 0;
    for (const SilenceRange &r : ranges)
        total += r.duration();
    // 因开启“自动去静音”而触发的自动分析：结果就绪后立即启用跳过
    if (m_autoSkipPending) {
        m_autoSkipPending = false;
        if (path == m_playerWidget->currentFilePath() && !ranges.isEmpty()) {
            m_playerWidget->setSilenceSkipEnabled(true);
            updatePlayerSilenceRegions(path);
            showStatusMessage(QStringLiteral("静音分析完成，已自动开启跳过：%1 段，约 %2 秒")
                                  .arg(ranges.size())
                                  .arg(static_cast<double>(total) / 1000.0, 0, 'f', 1),
                              6000);
            Logger::instance().info(QStringLiteral("自动去静音已启用（%1）")
                                        .arg(QFileInfo(path).fileName()));
            return;
        }
        // 未检出静音，或分析结束前已切换了视频：无法对当前视频启用，退回关闭
        revertSmartSilenceToggle();
        showStatusMessage(ranges.isEmpty()
                              ? QStringLiteral("未检测到明显静音段，自动去静音未开启")
                              : QStringLiteral("当前播放的视频已变化，自动去静音未开启"),
                          5000);
    } else if (ranges.isEmpty()) {
        showStatusMessage(QStringLiteral("未检测到明显的静音段"), 5000);
    } else {
        showStatusMessage(QStringLiteral("静音分析完成：%1 段，合计约 %2 秒")
                              .arg(ranges.size())
                              .arg(static_cast<double>(total) / 1000.0, 0, 'f', 1),
                          6000);
    }
    Logger::instance().info(
        QStringLiteral("静音分析完成（%1）：%2 段，合计 %3 秒")
            .arg(QFileInfo(path).fileName())
            .arg(ranges.size())
            .arg(static_cast<double>(total) / 1000.0, 0, 'f', 1));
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
    if (SilenceDetector::findFfmpeg().isEmpty()) {
        showStatusMessage(QStringLiteral("未找到 ffmpeg，请在设置中配置后再开启自动去静音"), 6000);
        revertSmartSilenceToggle();
        updateStatusBadge();
        return;
    }
    if (m_silenceBusy) { // 已有一次分析在跑，复用它结束后的结果
        m_autoSkipPending = true;
        showStatusMessage(QStringLiteral("静音分析进行中，完成后将自动开启跳过"), 5000);
        updateStatusBadge();
        return;
    }
    m_autoSkipPending = true;
    startSilenceDetection(path);
    updateStatusBadge();
}

void MainWindow::revertSmartSilenceToggle()
{
    m_silencePanel->setAutoSkip(false);
    if (auto *act = action(QStringLiteral("toggle.smartSilence"))) {
        QSignalBlocker b(act);
        act->setChecked(false);
    }
}

void MainWindow::updateStatusBadge()
{
    QStringList parts;
    if (action(QStringLiteral("toggle.enhance")) && action(QStringLiteral("toggle.enhance"))->isChecked())
        parts << QStringLiteral("画质增强");
    if (action(QStringLiteral("toggle.denoise")) && action(QStringLiteral("toggle.denoise"))->isChecked())
        parts << QStringLiteral("降噪");
    if (action(QStringLiteral("toggle.smartSilence")) && action(QStringLiteral("toggle.smartSilence"))->isChecked())
        parts << QStringLiteral("智能去静音");
    if (m_silenceBusy)
        parts << QStringLiteral("静音分析中");
    m_playerWidget->setBadgeText(parts.join(QStringLiteral(" · ")));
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
    connect(m_clipMgr, &ClipManagerWidget::manualAddRequested, this, &MainWindow::addManualClip);
    connect(m_clipMgr, &ClipManagerWidget::keywordDetectRequested, this,
            &MainWindow::detectClipKeywords);
    connect(m_clipMgr, &ClipManagerWidget::aiLabelRequested, this,
            [this]() { enqueueClipAiLabel(m_playerWidget->currentFilePath()); });
    connect(m_clipMgr, &ClipManagerWidget::jumpRequested, this, &MainWindow::handleClipJump);

    // 右侧断点标签面板
    connect(m_clipPanel, &ClipListPanel::jumpRequested, this, &MainWindow::handleClipJump);
    connect(m_clipPanel, &ClipListPanel::deleteRequested, this, [this](int index) {
        const QString path = m_playerWidget->currentFilePath();
        if (!path.isEmpty())
            ClipStore::instance().removeClipAt(path, index);
    });
    connect(m_clipPanel, &ClipListPanel::clearRequested, this, [this]() {
        const QString path = m_playerWidget->currentFilePath();
        if (!path.isEmpty())
            ClipStore::instance().clearClips(path);
    });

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
}

void MainWindow::syncClipsFor(const QString &path)
{
    m_clipPanel->setVideoPath(path);
    m_clipMgr->setVideoPath(path);
    rebuildClipMarkers(path);
}

void MainWindow::rebuildClipMarkers(const QString &path)
{
    if (path != m_playerWidget->currentFilePath() || path.isEmpty()) {
        m_playerWidget->setClipMarkers({});
        return;
    }
    QVector<ClipMarker> markers;
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    markers.reserve(clips.size());
    for (const Clip &c : clips) {
        ClipMarker mk;
        mk.startMs = c.start;
        mk.endMs = c.isRange() ? c.end : 0;
        mk.type = static_cast<int>(c.type);
        mk.label = c.label;
        markers << mk;
    }
    m_playerWidget->setClipMarkers(markers);
}

void MainWindow::addManualClip()
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty() || m_playerWidget->durationMs() <= 0) {
        showStatusMessage(QStringLiteral("请先打开并播放视频，再添加断点"));
        return;
    }
    const qint64 pos = qBound<qint64>(0, m_playerWidget->positionMs(),
                                      m_playerWidget->durationMs() - 1);
    // 附近已有断点则不重复
    const QVector<Clip> existing = ClipStore::instance().clips(path);
    for (const Clip &c : existing) {
        if (qAbs(c.start - pos) < 1500) {
            showStatusMessage(QStringLiteral("该位置附近（1.5s 内）已有断点"));
            return;
        }
    }
    Clip clip;
    clip.start = pos;
    clip.end = 0;
    clip.type = Clip::Manual;
    clip.label = QStringLiteral("手动断点");
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    for (const Subtitle::Cue &cue : cues) {
        if (pos >= cue.start && pos < cue.end) {
            clip.label = cue.text.trimmed();
            if (clip.label.size() > 24)
                clip.label = clip.label.left(24).trimmed() + QStringLiteral("…");
            break;
        }
    }
    ClipStore::instance().addClip(path, clip);
    Logger::instance().info(QStringLiteral("新增手动断点 @ %1：%2")
                                .arg(clipHms(pos), clip.label));
    showStatusMessage(QStringLiteral("已添加断点 @ %1").arg(clipHms(pos)));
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
    // 结合 AI：7B 模型可用时，按用户关键词（空=默认主题切分）分析字幕产出带标签的断点
    if (aiDetectAvailable() && m_taskMgr) {
        m_taskMgr->addTasks({path}, TaskOp::AiDetect, keywordText);
        if (const int qi = m_bottomTabs->indexOf(m_taskQueuePanel); qi >= 0)
            m_bottomTabs->setCurrentIndex(qi); // 切到任务队列页，直观看到执行进度
        showStatusMessage(keywordText.trimmed().isEmpty()
                              ? QStringLiteral("已加入 AI 断点识别（默认主题切分）")
                              : QStringLiteral("已按关键词加入 AI 断点识别"),
                          4000);
        return;
    }
    // 回退：本地模型不可用时，走原有 字面关键词匹配 / 段落空档切分
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    const QVector<Clip> clips = detectKeywordClips(path, cues, {keywordText});
    if (clips.isEmpty()) {
        const QString hint = keywordText.trimmed().isEmpty()
            ? QStringLiteral("未找到明显的段落间隔")
            : QStringLiteral("没有字幕句包含所输入的关键词");
        showStatusMessage(hint, 4000);
        Logger::instance().info(hint);
        return;
    }
    ClipStore::instance().addClips(path, clips);
    Logger::instance().info(QStringLiteral("关键词/段落检测完成，新增 %1 个断点：%2")
                                .arg(clips.size())
                                .arg(QFileInfo(path).fileName()));
    showStatusMessage(QStringLiteral("已按关键词/段落新增 %1 个断点").arg(clips.size()), 6000);
    m_bottomTabs->setCurrentIndex(1);
    m_rightTabs->setCurrentIndex(1);
}

void MainWindow::detectClipKeywords(const QString &keywordText)
{
    runClipKeywords(m_playerWidget->currentFilePath(), keywordText);
}

bool MainWindow::aiLabelAvailable() const
{
    const QString cli = LlmUtils::locateLlamaCli();
    if (cli.isEmpty() || !QFileInfo::exists(cli))
        return false;
    const QString model = LlmUtils::locateGguf(AppSettings::polishModelPath(),
                                               QStringList{QStringLiteral("1.5b")});
    return !model.isEmpty() && QFileInfo::exists(model);
}

bool MainWindow::aiDetectAvailable() const
{
    const QString cli = LlmUtils::locateLlamaCli();
    if (cli.isEmpty() || !QFileInfo::exists(cli))
        return false;
    const QString model = LlmUtils::locateGguf(AppSettings::summaryModelPath(),
                                               QStringList{QStringLiteral("3b"),
                                                           QStringLiteral("7b"),
                                                           QStringLiteral("8b"),
                                                           QStringLiteral("14b"),
                                                           QStringLiteral("4b")},
                                               QStringList{QStringLiteral("1.5b")});
    return !model.isEmpty() && QFileInfo::exists(model);
}

void MainWindow::enqueueClipAiLabel(const QString &path)
{
    if (!m_taskMgr)
        return;
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("请先打开一个视频"), 4000);
        return;
    }
    if (!ClipStore::instance().hasClips(path)) {
        showStatusMessage(QStringLiteral("该视频还没有断点，先检测/添加断点再打标签"), 4000);
        return;
    }
    if (!aiLabelAvailable()) {
        showStatusMessage(QStringLiteral("未找到 1.5B 校对模型，无法 AI 打关键词"), 4000);
        return;
    }
    m_taskMgr->addTasks({path}, TaskOp::ClipLabel);
    if (const int qi = m_bottomTabs->indexOf(m_taskQueuePanel); qi >= 0)
        m_bottomTabs->setCurrentIndex(qi); // 切到任务队列页，直观看到执行进度
    showStatusMessage(QStringLiteral("已加入 AI 给断点打关键词"), 4000);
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
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    for (const Subtitle::Cue &cue : cues) {
        if (ms >= cue.start && ms < cue.end) {
            clip.label = cue.text.trimmed();
            if (clip.label.size() > 24)
                clip.label = clip.label.left(24).trimmed() + QStringLiteral("…");
            break;
        }
    }
    ClipStore::instance().addClip(path, clip);
    Logger::instance().info(QStringLiteral("实时场景切换断点 @ %1").arg(clipHms(clip.start)));
}

void MainWindow::jumpToClip(bool next)
{
    const QString path = m_playerWidget->currentFilePath();
    if (path.isEmpty())
        return;
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    if (clips.isEmpty()) {
        showStatusMessage(QStringLiteral("当前视频没有断点"));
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
        showStatusMessage(QStringLiteral("已是最后一个断点"));
    } else {
        const Clip *target = nullptr;
        for (const Clip &c : clips) {
            if (c.start < pos - 300)
                target = &c;
        }
        if (target)
            handleClipJump(target->start);
        else
            showStatusMessage(QStringLiteral("已是第一个断点"));
    }
}

void MainWindow::applySubtitleSettings()
{
    m_playerWidget->setSubtitleFontFamily(AppSettings::subtitleFontFamily());
    m_playerWidget->setSubtitleTextColor(AppSettings::subtitleTextColor());
    m_playerWidget->setSubtitleFontSize(AppSettings::subtitleFontSize());
    m_playerWidget->setSubtitleHighlightColor(AppSettings::subtitleKeywordColor());
    m_playerWidget->setClipMarkerColor(AppSettings::clipMarkerColor());
    // 播放类设置也在这里统一应用（启动与设置保存各调用一次）
    m_playerWidget->setSeekStepSeconds(AppSettings::seekStepSeconds());
}

void MainWindow::syncSubtitlesFor(const QString &path)
{
    if (path.isEmpty())
        return;
    ensureCachedSubtitles(path);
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
        // 已有字幕直接叠加（磁盘缓存 → 内存均已就绪）；否则走实时字幕控制器（B 站式：从当前播放位置边看边出）
        ensureCachedSubtitles(path);
        if (SubtitleStore::instance().hasCues(path)) {
            m_playerWidget->setSubtitles(SubtitleStore::instance().cues(path));
        } else {
            startSubtitleGeneration(path);
        }
    } else {
        m_playerWidget->setSubtitleEnabled(false);
        m_liveSub->stop(); // 停止实时识别（已识别的字幕保留）
        statusBar()->showMessage(QStringLiteral("已关闭字幕叠加"), 3000);
    }
}

// 引擎/来源 id → 界面显示名（用于字幕“模型一致”提示）
static QString subtitleModelLabel(const QString &model)
{
    if (model == QStringLiteral("sensevoice"))
        return QStringLiteral("SenseVoice");
    if (model == QStringLiteral("whisper"))
        return QStringLiteral("Whisper");
    if (model == QStringLiteral("mock"))
        return QStringLiteral("模拟引擎");
    return model.isEmpty() ? QStringLiteral("未知") : model;
}

void MainWindow::polishSubtitles(const QString &path)
{
    if (path.isEmpty() || !m_polisher || !m_polisher->available())
        return;
    if (!AppSettings::autoPolishSubtitles() || !SubtitleStore::instance().hasCues(path))
        return;
    if (!m_courseList->hasPath(path))
        return; // 已移除的课程：不再为其排队校对（防迟到完成事件复活已删数据）
    // 全片分块后台校对：一块一次 llama-cli 调用，内部队列串行，失败那块保留原文
    const QVector<Subtitle::Cue> all = SubtitleStore::instance().cues(path);
    constexpr int kChunk = 30;
    int done = 0;
    for (int i = 0; i < all.size(); i += kChunk) {
        const QVector<Subtitle::Cue> chunk = all.mid(i, kChunk);
        m_polisher->polishAsync(path, chunk);
        done += chunk.size();
    }
    Logger::instance().info(QStringLiteral("AI 校对：已提交整片 %1 行字幕分块(%2)")
                                .arg(done)
                                .arg(QFileInfo(path).fileName()));
}

void MainWindow::startSubtitleGeneration(const QString &path, bool quiet)
{
    if (path.isEmpty()) {
        statusBar()->showMessage(QStringLiteral("请先打开一个视频再生成字幕"), 4000);
        return;
    }
    // 此前识别并优化过的字幕已在磁盘 → 先装载，命中则下方“已有字幕”路径直接跳过重新生成
    ensureCachedSubtitles(path);
    const QString curModel = resolveAsrEngineId();
    // 旧模型标记必须先取后写：缓存装载带来的标记若被当前模型覆盖，
    // “模型不一致→确认重生成”的比对将永远相等而失效
    const bool hasExisting = SubtitleStore::instance().hasCues(path);
    const QString oldModel = hasExisting ? SubtitleStore::instance().subtitleModel(path)
                                         : QString();
    if (!hasExisting)
        SubtitleStore::instance().setSubtitleModel(path, curModel);

    if (hasExisting) {
        if (oldModel.isEmpty() || oldModel == curModel) {
            if (!quiet)
                statusBar()->showMessage(
                    oldModel.isEmpty()
                        ? QStringLiteral("该视频已有字幕（可直接叠加/编辑）")
                        : QStringLiteral("当前模型一致（%1），字幕已就绪，无需重新生成")
                              .arg(subtitleModelLabel(curModel)),
                    4000);
            return;
        }
        // 模型不一致：确认后用新模型覆盖重生成（仅用于不同 ASR 模型之间切换）
        const auto ans = QMessageBox::question(
            this, QStringLiteral("更改字幕模型"),
            QStringLiteral("该视频现有字幕由「%1」生成，当前模型为「%2」。\n"
                           "重新生成将以「%2」覆盖现有字幕，确定继续吗？")
                .arg(subtitleModelLabel(oldModel), subtitleModelLabel(curModel)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            if (!quiet)
                statusBar()->showMessage(QStringLiteral("已取消重新生成"), 3000);
            return;
        }
        Logger::instance().info(QStringLiteral("按新模型重新生成字幕：%1（%2 → %3）")
                                    .arg(QFileInfo(path).fileName(), oldModel, curModel));
        SubtitleStore::instance().removeCues(path); // 清旧字幕，走下方生成流程
        SubtitleStore::instance().setSubtitleModel(path, curModel); // 标记本次生成所用模型
        SubtitleCache::remove(path); // 磁盘缓存一并清掉，避免旧字幕被再次装载
        if (path == m_playerWidget->currentFilePath())
            m_playerWidget->clearSubtitles();
        if (path == m_subtitleEditor->videoPath())
            m_subtitleEditor->reload();
    }

    // 一律走语音生成：当前片→实时识别，其他片→任务队列整段（不再检测内嵌字幕轨）
    queueSubtitleGeneration(path, quiet);
}

void MainWindow::queueSubtitleGeneration(const QString &path, bool quiet)
{
    // 当前正在播放的视频：走实时字幕控制器（B 站式边看边出）；
    // 同时在任务队列里挂一行「实时字幕」监视进度（识别完整后自动置为“完成”）
    if (path == m_playerWidget->currentFilePath()) {
        if (!m_liveSub->isActiveFor(path)) {
            m_liveSub->startFor(path, m_playerWidget->positionMs(),
                                m_playerWidget->durationMs());
            ensureLiveSubtitleTask();
        }
        return;
    }
    // 非当前视频：后台整段生成（已有一条同视频的字幕任务排队/执行中，则不重复加入）
    bool pending = false;
    if (m_taskMgr) {
        for (const TaskItem &t : m_taskMgr->tasks()) {
            if (t.path == path && t.op == TaskOp::Subtitle
                && (t.state == TaskState::queued() || t.state == TaskState::running())) {
                pending = true;
                break;
            }
        }
    }
    if (pending) {
        if (!quiet)
            statusBar()->showMessage(QStringLiteral("该视频的生成字幕任务已在队列中"), 3000);
        return;
    }
    if (m_taskMgr)
        m_taskMgr->addTasks({path}, TaskOp::Subtitle); // 空闲时自动执行
    Logger::instance().info(QStringLiteral("已加入队列生成字幕：%1").arg(QFileInfo(path).fileName()));
    if (!quiet) {
        if (const int qi = m_bottomTabs->indexOf(m_taskQueuePanel); qi >= 0)
            m_bottomTabs->setCurrentIndex(qi); // 切到任务队列页，直观看到执行进度
        statusBar()->showMessage(
            QStringLiteral("已加入队列生成字幕：%1").arg(QFileInfo(path).fileName()), 4000);
    }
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
    if (m_liveSub->isActiveFor(path))
        m_liveSub->stop();
    if (m_taskMgr) {
        QList<int> ids;
        for (const TaskItem &t : m_taskMgr->tasks())
            if (t.path == path)
                ids << t.id;
        if (!ids.isEmpty())
            m_taskMgr->removeTasks(ids);
    }
    if (m_polisher)
        m_polisher->cancelFor(path); // 丢弃该视频排队/在跑的 AI 校对块

    // 各存储与磁盘缓存
    SubtitleStore::instance().removeCues(path);
    SubtitleCache::remove(path); // 字幕成稿缓存
    ClipStore::instance().clearClips(path);
    SilenceStore::instance().clearRanges(path);
    HistoryStore::instance().removeRecord(path); // 观看历史（续播位置/播放次数）
    AsrHelpers::removeCachedWav(path);           // 整片识别用的音频缓存
    m_playerWidget->removeDenoiseCopy(path);     // 音频降噪副本

    // 最近播放菜单（QSettings 独立列表）
    if (m_recentPaths.removeAll(path) > 0) {
        QSettings settings;
        settings.setValue(QStringLiteral("recent/paths"), m_recentPaths);
        rebuildRecentMenu();
    }

    // 正在展示该视频的面板跟着清空
    if (m_summaryWidget->videoPath() == path)
        m_summaryWidget->setVideo(QString(), 0);
    if (m_subtitleEditor->videoPath() == path)
        m_subtitleEditor->setVideo(QString());

    // 当前正在播放该视频 → 清画面叠加
    if (path == m_playerWidget->currentFilePath()) {
        m_playerWidget->clearSubtitles();
        m_playerWidget->setClipMarkers({});
        m_playerWidget->setSilenceSkipEnabled(false);
        if (auto *act = action(QStringLiteral("toggle.smartSilence"))) {
            QSignalBlocker b(act);
            act->setChecked(false);
        }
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
        purgeVideoData(path);
        Logger::instance().info(QStringLiteral("已从课程列表移除并清理全部相关数据：%1")
                                    .arg(QFileInfo(path).fileName()));
    } else if (op == QStringLiteral("removeMulti")) {
        const QStringList sel = m_courseList->selectedPaths();
        for (const QString &p : sel)
            purgeVideoData(p);
        Logger::instance().info(QStringLiteral("已移除所选 %1 个文件").arg(sel.size()));
    } else if (op == QStringLiteral("batch")) {
        Logger::instance().info(QStringLiteral("批量处理入口（将在 M6 接入）"));
        statusBar()->showMessage(QStringLiteral("批量处理将在任务系统模块接入"), 4000);
    } else if (op == QStringLiteral("subtitle")) {
        startSubtitleGeneration(path);
    } else if (op == QStringLiteral("detect")) {
        runClipKeywords(path, QString());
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
