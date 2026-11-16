// ===== AI 助手对话小窗实现 =====
#include "assistantdialog.h"

#include <QCloseEvent>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QWindow>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSizeGrip>
#include <QSettings>
#include <QSplitter>
#include <QToolButton>
#include <QTextBrowser>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

#include "llmutils.h" // formatDuration（画面行时间标签）

namespace {

// 会话消息的配色（与全局深色主题一致：强调蓝=用户、语义绿=助手、灰=系统）
const char kUserColor[] = "#7FB3E8";
const char kAgentColor[] = "#8BC7A0";
const char kSystemColor[] = "#9E9E9E";
const char kErrorColor[] = "#EF5350";

} // namespace

// [HH:MM:SS] / [MM:SS] 时间引用，兼容全角【】——答疑/提炼/嵌帧/点击跳转共用。
// 此前这份正则在对话链接化/嵌帧/内嵌图四处各抄一份且只认半角[]，模型偶尔
// 输出【00:12】时那句就点不了也配不了图（用户报"时间相关的总出问题"之一）。
const QRegularExpression &AssistantDialog::timestampRegex()
{
    static const QRegularExpression re(
        QStringLiteral("[\\[【]\\s*(\\d{1,2}:\\d{2}(?::\\d{2})?)\\s*[\\]】]"));
    return re;
}

qint64 AssistantDialog::timestampMs(const QString &hms)
{
    qint64 sec = 0;
    const QStringList parts = hms.split(QLatin1Char(':'));
    for (const QString &p : parts)
        sec = sec * 60 + p.toLongLong();
    return sec * 1000;
}

QString AssistantDialog::linkifyTimestamps(const QString &plain)
{
    const QString escaped = plain.toHtmlEscaped();
    const QRegularExpression &re = timestampRegex();
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(escaped);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        out += escaped.mid(last, m.capturedStart() - last);
        // "MM:SS" 补全为 "HH:MM:SS" 再换算秒（与播放器时间显示口径一致）
        out += QStringLiteral("<a href=\"#t=%1\" style=\"color:#4A90D9;\">%2</a>")
                   .arg(QString::number(timestampMs(m.captured(1)) / 1000), m.captured(0));
        last = m.capturedEnd();
    }
    out += escaped.mid(last);
    return out.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
}

// 全锚点链接化：时间戳之后补讲义页码（实现收敛在 LlmUtils::linkifyPageRefs 单处）。
// 换行 → <br> 放最后一步，与 linkifyTimestamps 的口径一致
QString AssistantDialog::linkifyAll(const QString &plain, const QStringList &docPaths)
{
    return LlmUtils::linkifyPageRefs(linkifyTimestamps(plain), docPaths);
}

AssistantDialog::AssistantDialog(QWidget *parent)
    : QDialog(parent, Qt::Window | Qt::FramelessWindowHint) // 千问式无边框小窗（自绘标题条）
{
    // 主窗口以无 parent 方式创建本窗：Windows 不把窗口"拥有"于主窗口 →
    // 任务栏给独立按钮、最小化正常进任务栏（owned 窗口才会缩到屏幕左下角），
    // 与主窗口并行使用（像浏览器的两个窗口；主窗口可盖住助手，属预期）。
    setWindowTitle(QStringLiteral("AI 助手 — 知映"));
    // 左右分栏的合并单窗：右=知识五视图（主窗口构造后立即 attachKnowledge 挂入）
    resize(1120, 640);
    setMinimumSize(960, 560);
    const QByteArray geo = QSettings().value(QStringLiteral("assistant/windowGeometry2")).toByteArray();
    if (!geo.isEmpty())
        restoreGeometry(geo); // 恢复的旧几何会被 setMinimumSize 钳到分栏可用宽度

    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);
    rootLay->addWidget(buildTitleBar());

    // 分栏体：左=对话列，右=知识面板挂载点（attachKnowledge 常驻挂入；可折叠见下）
    auto *split = new QSplitter(Qt::Horizontal, this);
    m_split = split;
    split->setChildrenCollapsible(false);
    split->addWidget(buildChatColumn(split));

    m_rightPlace = new QWidget(split);
    auto *rl = new QVBoxLayout(m_rightPlace);
    rl->setContentsMargins(4, 4, 4, 4);
    rl->setSpacing(4);
    m_knowledgeSlot = new QWidget(m_rightPlace);
    auto *sl = new QVBoxLayout(m_knowledgeSlot);
    sl->setContentsMargins(0, 0, 0, 0);
    rl->addWidget(m_knowledgeSlot, 1);

    split->addWidget(m_rightPlace);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setSizes({400, 700});
    // 折叠态记忆（2026-11-16 用户定案：默认收起）：键存在=用户点过折叠钮，按其选择；
    // 键不存在=从未切换 → 默认收起且不落键（保持"未设置"语义，persist=false 只应用）
    const QString kCollapse = QStringLiteral("assistant/knowledgeCollapsed");
    QSettings cfg;
    if (cfg.contains(kCollapse))
        applyKnowledgePanel(!cfg.value(kCollapse).toBool());
    else
        applyKnowledgePanel(false, false);
    auto *bodyWrap = new QWidget(this);
    auto *bl = new QHBoxLayout(bodyWrap);
    bl->setContentsMargins(6, 6, 6, 6);
    bl->setSpacing(0);
    bl->addWidget(split);
    rootLay->addWidget(bodyWrap, 1);

    // 右下角拖拽缩放（无边框窗口没有系统缩放边）
    m_grip = new QSizeGrip(this);
    m_grip->setFixedSize(16, 16);

    // 流式刷新节流：增量只存文本，定时器统一重绘（120ms 足够顺滑且不抖动）
    m_flushTimer.setSingleShot(true);
    m_flushTimer.setInterval(120);
    connect(&m_flushTimer, &QTimer::timeout, this, [this] {
        m_flushPending = false;
        render();
    });

    // 首次打开的引导语
    m_entries.append(
        { System,
          QStringLiteral("我是知映的 AI 助手，可以直接告诉我要做什么，例如："
                         "「生成内容总结」「把讲到栈的地方标成标签」「搜一下 二叉树」"
                         "「跳到 12:30」，或就视频内容向我提问。") });
    setVideoInfo(QStringLiteral("未打开视频"));
    render();
}

// 自绘标题条：拖动区（空白处按住移动窗口）+ 最小化 + 关闭
QWidget *AssistantDialog::buildTitleBar()
{
    m_titleBar = new QWidget(this);
    m_titleBar->setObjectName(QStringLiteral("assistantTitleBar"));
    m_titleBar->setFixedHeight(34);
    m_titleBar->setStyleSheet(QStringLiteral(
        "#assistantTitleBar { background:#333333; border-bottom:1px solid #444444; }"));

    auto *lay = new QHBoxLayout(m_titleBar);
    lay->setContentsMargins(10, 0, 6, 0);
    lay->setSpacing(2);
    auto *title = new QLabel(QStringLiteral("AI 助手 — 知映"), m_titleBar);
    // background:transparent：全局主题给 QWidget 的 #2D2D2D 会盖在 #333333 标题条上形成深色补丁
    title->setStyleSheet(QStringLiteral("color:#E6E6E6; font-weight:bold; background:transparent;"));
    title->setAttribute(Qt::WA_TransparentForMouseEvents); // 按压落到标题条本体 → 拖动
    lay->addWidget(title);
    lay->addStretch(1);

    auto mkBtn = [this, &lay](const QString &text, const QString &tip) {
        auto *btn = new QToolButton(m_titleBar);
        btn->setText(text);
        btn->setToolTip(tip);
        btn->setAutoRaise(true);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setStyleSheet(QStringLiteral(
            "QToolButton { border:none; padding:2px 8px; color:#E6E6E6; }"
            "QToolButton:hover { background:#4A4A4A; border-radius:3px; }"
            "QToolButton:checked { background:#4A90D9; color:white; }"));
        lay->addWidget(btn);
        return btn;
    };
    // 知识区折叠钮（2026-11-16）：‹=点一下收进左侧（对话列占满）；收起态箭头朝右=展开。
    // checked 态蓝底=当前展开。applyKnowledgePanel 在构造末尾会按记忆态刷文案
    m_knowledgeToggle = mkBtn(QStringLiteral("‹ 知识库"), QStringLiteral("折叠右侧知识区"));
    m_knowledgeToggle->setCheckable(true);
    connect(m_knowledgeToggle, &QToolButton::clicked, this,
            &AssistantDialog::toggleKnowledgePanel);
    auto *minBtn = mkBtn(QStringLiteral("—"), QStringLiteral("最小化"));
    connect(minBtn, &QToolButton::clicked, this, &QWidget::showMinimized);
    auto *closeBtn = mkBtn(QStringLiteral("✕"), QStringLiteral("关闭"));
    connect(closeBtn, &QToolButton::clicked, this, &QWidget::close);

    m_titleBar->installEventFilter(this); // 空白处按住拖动移动窗口
    return m_titleBar;
}

// 知识面板挂进本窗右侧（主窗口在构造后立即调用；常驻，无拆分路径）
void AssistantDialog::attachKnowledge(QWidget *w)
{
    if (!m_knowledgeSlot || !w)
        return;
    m_knowledgeSlot->layout()->addWidget(w);
    w->show();
}

// 右侧知识区折叠/展开（2026-11-16）。visible=false 折叠：m_rightPlace hide() 后
// QSplitter 自动把空间让给对话列（childrenCollapsible(false) 只约束拖拽收拢，
// 不拦程序化 hide）；visible=true 展开：还原折叠前的列宽（无记录用默认 400/700）。
// 折叠态写 QSettings（跨会话记忆），并同步标题条钮的选中态/箭头文案与窗口最小宽
// （折叠后允许收窄成纯对话小窗——对话列最小 340 + 左右 12px 边距 + 余量；展开恢复 960）。
void AssistantDialog::applyKnowledgePanel(bool visible, bool persist)
{
    if (!m_split || !m_rightPlace)
        return;
    // isVisibleTo：构造期（窗未 show 过）也要能识别"当前处于展开态"，才能存列宽
    const bool currentlyExpanded = m_rightPlace->isVisibleTo(m_split);
    if (!visible && currentlyExpanded)
        m_lastSplitSizes = m_split->sizes(); // 折叠前记住列宽（展开时原样还原）
    m_rightPlace->setVisible(visible);
    if (visible)
        m_split->setSizes(m_lastSplitSizes.isEmpty() ? QList<int>{400, 700}
                                                     : m_lastSplitSizes);
    setMinimumSize(visible ? 960 : 420, 560);
    if (m_knowledgeToggle) {
        m_knowledgeToggle->setChecked(visible);
        m_knowledgeToggle->setText(visible ? QStringLiteral("‹ 知识库")
                                           : QStringLiteral("知识库 ›"));
        m_knowledgeToggle->setToolTip(visible ? QStringLiteral("折叠右侧知识区（对话列占满窗口）")
                                              : QStringLiteral("展开右侧知识区"));
    }
    // 只在用户主动切换（toggle 路径）时持久化；默认收起的构造期不写键，
    // 否则默认值一写死，将来改默认就对老用户失效（键缺失才走默认）
    if (persist)
        QSettings().setValue(QStringLiteral("assistant/knowledgeCollapsed"), !visible);
}

void AssistantDialog::toggleKnowledgePanel()
{
    if (m_rightPlace)
        applyKnowledgePanel(!m_rightPlace->isVisibleTo(m_split));
}

// 左侧对话列：视频状态行 + 聊天区 + 状态行 + 快捷短语 + 输入行（单一构建点，
// 纯对话模式与左右分栏模式共用）
QWidget *AssistantDialog::buildChatColumn(QWidget *parent)
{
    auto *col = new QWidget(parent);
    auto *lay = new QVBoxLayout(col);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);

    // ---- 头部行：当前视频状态 + 新对话（市面 AI 助手标配的"开新会话"）----
    auto *headRow = new QHBoxLayout();
    headRow->setSpacing(4);
    m_video = new QLabel(col);
    m_video->setWordWrap(true);
    m_video->setStyleSheet(
        QStringLiteral("color:%1; font-size:12px; padding:2px 4px;").arg(kSystemColor));
    headRow->addWidget(m_video, 1);
    m_newChat = new QPushButton(QStringLiteral("新对话"), col);
    m_newChat->setStyleSheet(QStringLiteral("QPushButton { font-size:12px; padding:2px 8px; }"));
    m_newChat->setToolTip(QStringLiteral("清空当前对话（右侧知识内容不受影响）"));
    connect(m_newChat, &QPushButton::clicked, this, &AssistantDialog::newChatRequested);
    headRow->addWidget(m_newChat);
    lay->addLayout(headRow);

    // ---- 聊天区 ----
    m_chat = new QTextBrowser(col);
    m_chat->setOpenLinks(false);
    m_chat->setStyleSheet(QStringLiteral(
        "QTextBrowser { background:#262626; border:1px solid #444444; border-radius:4px;"
        " padding:6px; font-size:13px; }"));
    connect(m_chat, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        const QString frag = url.fragment();
        if (frag.startsWith(QStringLiteral("t="))) {
            // 时间戳链接 #t=秒 → 播放器跳转
            emit seekRequested(qint64(frag.mid(2).toDouble() * 1000));
        } else if (url.scheme() == QLatin1String("pdfpage")) {
            // 讲义页码链接 → 打开 PDF 查看器定位该页（候选文档表编码在 path，
            // 多份时主窗口按"哪份有此页"消歧）
            const QString path = url.path(); // QUrl 已做 percent 解码，候选表原样还原
            const QString docList = path.startsWith(QLatin1Char('/')) ? path.mid(1) : path;
            QUrlQuery q(url);
            emit openPdfPageRequested(docList, q.queryItemValue(QStringLiteral("n")).toInt());
        } else if (url.scheme() == QLatin1String("paperdl")) {
            // 文献「📥 入库」链接 → 主窗口下载 PDF 并挂到当前视频讲义（idx=结果集下标）
            bool idxOk = false;
            const int idx = url.path().remove(QLatin1Char('/')).toInt(&idxOk);
            if (idxOk)
                emit downloadPaperRequested(idx);
        } else if (frag == QStringLiteral("retry")) {
            // 失败重试（市面 AI 助手同款）：重发最近一句
            if (!m_busy && !m_lastUserText.isEmpty()) {
                appendUserMessage(m_lastUserText);
                emit userSubmitted(m_lastUserText);
            }
        }
    });
    lay->addWidget(m_chat, 1);

    // ---- 状态行 ----
    m_status = new QLabel(col);
    m_status->setStyleSheet(
        QStringLiteral("color:%1; font-size:12px; padding:0 4px;").arg(kSystemColor));
    m_status->hide();
    lay->addWidget(m_status);

    // ---- 快捷短语 ----
    auto *chipRow = new QHBoxLayout();
    chipRow->setSpacing(4);
    const QStringList chips = {
        QStringLiteral("生成内容总结"), QStringLiteral("生成知识卡片"),
        QStringLiteral("生成思维导图")
    };
    for (const QString &text : chips) {
        auto *btn = new QPushButton(text, col);
        btn->setStyleSheet(QStringLiteral("QPushButton { font-size:12px; padding:2px 8px; }"));
        // NoFocus：点击后焦点回输入框，防止回车/空格误触按钮（暂停/发送切换的同类坑）
        btn->setFocusPolicy(Qt::NoFocus);
        connect(btn, &QPushButton::clicked, this, [this, text] { submitPreset(text); });
        chipRow->addWidget(btn);
        m_chips.append(btn);
    }
    chipRow->addStretch(1);
    lay->addLayout(chipRow);

    // ---- 输入行 ----
    auto *inputRow = new QHBoxLayout();
    inputRow->setSpacing(6);
    m_input = new QLineEdit(col);
    m_input->setPlaceholderText(QStringLiteral("例如：帮我生成这节课的复习导图"));
    // 忙碌中输入不禁用：可以先把下一句打好（回车暂不发、文本保留，工作完再发）
    connect(m_input, &QLineEdit::returnPressed, this, &AssistantDialog::sendCurrentInput);
    inputRow->addWidget(m_input, 1);
    m_send = new QPushButton(QStringLiteral("发送"), col);
    m_send->setMinimumWidth(64);
    // NoFocus 是关键：点完发送焦点立即回输入框——否则按钮保持焦点，用户再按回车
    // 会激活它（此时文案已是「暂停」）把进行中的工作打断（用户实测踩中的坑）
    m_send->setFocusPolicy(Qt::NoFocus);
    // 忙碌中 = 暂停按钮（市面 AI 助手同款：生成可中途打断）
    connect(m_send, &QPushButton::clicked, this, [this] {
        if (m_busy) {
            m_stopGuardMs = QDateTime::currentMSecsSinceEpoch();
            emit stopRequested();
        } else if (QDateTime::currentMSecsSinceEpoch() - m_stopGuardMs > 400) {
            // 双击暂停的第二击会落在已变回「发送」的按钮上——400ms 内不转发送，
            // 防止把生成期间打好的草稿误发出去
            sendCurrentInput();
        }
    });
    inputRow->addWidget(m_send);
    lay->addLayout(inputRow);

    m_newChat->setFocusPolicy(Qt::NoFocus);
    col->setMinimumWidth(340);
    return col;
}

void AssistantDialog::setVideoInfo(const QString &html)
{
    m_video->setText(html);
}

void AssistantDialog::appendUserMessage(const QString &text)
{
    m_lastUserText = text; // 失败重试的"上一句"
    m_entries.append({ User, text.toHtmlEscaped() });
    render();
}

void AssistantDialog::beginAgentMessage()
{
    m_streamText.clear();
    m_streamActive = true;
    render();
}

void AssistantDialog::appendAgentDelta(const QString &fullText)
{
    m_streamText = fullText;
    if (!m_streamActive) { // 迟到的增量（无气泡）→ 补开一个
        m_streamActive = true;
    }
    if (!m_flushPending) {
        m_flushPending = true;
        m_flushTimer.start();
    }
}

void AssistantDialog::finishAgentMessage(bool ok, const QString &html)
{
    if (m_streamActive) {
        m_streamActive = false;
        m_flushPending = false;
        m_flushTimer.stop();
        m_streamText.clear();
    }
    QString body = html;
    if (body.isEmpty())
        body = ok ? QStringLiteral("（无内容）") : QStringLiteral("（出错了）");
    if (!ok)
        body = QStringLiteral("<span style=\"color:%1;\">%2</span>").arg(kErrorColor, body);
    m_entries.append({ Agent, body });
    if (!ok && !m_lastUserText.isEmpty()) {
        // 失败重试入口（市面 AI 助手同款）：一键重发最近一句
        m_entries.append(
            { System, QStringLiteral("<a href=\"#retry\" style=\"color:#4A90D9;\">重试上一句</a>") });
    }
    render();
}

void AssistantDialog::appendSystemMessage(const QString &html)
{
    m_entries.append({ System, html });
    render();
}

// 「暂停」收尾：流式气泡若还挂着（▌）先关闭为"（已停止）"，再补系统提示。
// 只 setBusy 不关气泡会让 ▌ 残留在会话里（直至下一条消息才消失）。
void AssistantDialog::finishStopped()
{
    if (m_streamActive) {
        m_streamActive = false;
        m_flushPending = false;
        m_flushTimer.stop();
        const QString partial = m_streamText;
        m_streamText.clear();
        m_entries.append(
            { Agent, QStringLiteral("%1<i>（已停止）</i>").arg(partial.toHtmlEscaped()) });
    }
    m_entries.append({ System, QStringLiteral("已停止当前请求。") });
    render();
}

// 画面缩略图行：每帧独立一行、可点跳转（#t=秒锚点走既有 seekRequested 管线）。
// width=240 控制占位；图片缺失时 QTextBrowser 显示裂图占位，无碍交互。
void AssistantDialog::appendAgentImages(const QVector<QPair<qint64, QString>> &frames)
{
    if (frames.isEmpty())
        return;
    QString html;
    for (const auto &f : frames) {
        const qint64 sec = qMax<qint64>(0, f.first / 1000);
        html += QStringLiteral(
                    "<p><a href=\"#t=%1\"><img src=\"%2\" width=\"240\" "
                    "style=\"border:1px solid #444444;border-radius:4px;\"></a>"
                    "&nbsp;<span style=\"color:#9E9E9E;\">[%3]</span></p>")
                    .arg(QString::number(sec),
                         QUrl::fromLocalFile(f.second).toString(),
                         LlmUtils::formatDuration(sec));
    }
    m_entries.append({ Agent, html });
    render();
}

void AssistantDialog::setBusy(bool busy, const QString &info)
{
    m_busy = busy;
    // 发送钮两态：空闲=发送 / 忙碌=暂停（点击即中止在途工作，见构造里的 clicked 分流）。
    // 输入框忙碌时保持可用——用户可先把下一句打好（回车暂不发送、文本保留）
    m_send->setText(busy ? QStringLiteral("暂停") : QStringLiteral("发送"));
    for (QPushButton *btn : m_chips)
        btn->setEnabled(!busy);
    m_newChat->setEnabled(!busy);
    if (busy && !info.isEmpty()) {
        m_status->setText(info);
        m_status->show();
    } else {
        m_status->hide();
    }
}

void AssistantDialog::clearConversation()
{
    m_flushPending = false;
    m_flushTimer.stop();
    m_streamActive = false;
    m_streamText.clear();
    m_lastUserText.clear();
    m_entries.clear();
    m_entries.append(
        { System,
          QStringLiteral("新对话已开始。可以直接说，例如：「生成内容总结」「把讲到栈的地方"
                         "标成标签」「搜一下 二叉树」「跳到 12:30」，或就视频内容向我提问。") });
    render();
}

void AssistantDialog::sendCurrentInput()
{
    const QString text = m_input->text().trimmed();
    if (text.isEmpty() || m_busy)
        return; // 忙碌时回车不发送也不清空——已打好的话保留，工作完再发
    m_input->clear();
    m_input->setFocus(); // 发送后焦点回输入框（连续对话不用点回输入框）
    appendUserMessage(text);
    emit userSubmitted(text);
}

void AssistantDialog::submitPreset(const QString &text)
{
    if (m_busy)
        return;
    appendUserMessage(text);
    emit userSubmitted(text);
}

void AssistantDialog::render()
{
    QString html;
    html += QStringLiteral("<style>"
                           "p { margin:5px 0; line-height:1.45; }"
                           "a { color:#4A90D9; }"
                           // 文献对比表（样式蓝本 mdrender.cpp styleBlock；对话列窄，
                           // padding 收小字号降一档防撑爆）
                           "table { border-collapse:collapse; margin:4px 0; }"
                           "th { border:1px solid #555555; padding:2px 6px; background:#333333;"
                           " font-size:12px; }"
                           "td { border:1px solid #555555; padding:2px 6px; font-size:12px; }"
                           "</style>");
    for (const Entry &e : m_entries) {
        switch (e.role) {
        case User:
            html += QStringLiteral("<p><b style=\"color:%1;\">你：</b>%2</p>").arg(kUserColor, e.html);
            break;
        case Agent:
            html += QStringLiteral("<p><b style=\"color:%1;\">助手：</b>%2</p>").arg(kAgentColor, e.html);
            break;
        case System:
            html += QStringLiteral("<p style=\"color:%1;\"><i>%2</i></p>").arg(kSystemColor, e.html);
            break;
        }
    }
    if (m_streamActive) // 流式气泡：全文 + 闪烁光标
        html += QStringLiteral("<p><b style=\"color:%1;\">助手：</b>%2▌</p>")
                    .arg(kAgentColor, m_streamText.toHtmlEscaped().replace(
                                          QLatin1Char('\n'), QStringLiteral("<br>")));
    // 滚动保持（市面 AI 助手同款）：贴底才自动跟随；回看历史时恢复原位置——
    // setHtml 重建文档会把滚动条钳到 0，不恢复则流式期间每次刷新都被拽回顶部
    QScrollBar *bar = m_chat->verticalScrollBar();
    const bool atBottom = bar->value() >= bar->maximum() - 40;
    const int keepPos = bar->value();
    m_chat->setHtml(html);
    if (atBottom)
        bar->setValue(bar->maximum());
    else
        bar->setValue(keepPos);
}

void AssistantDialog::saveGeometry_() const
{
    QSettings().setValue(QStringLiteral("assistant/windowGeometry2"), saveGeometry());
}

void AssistantDialog::hideEvent(QHideEvent *event)
{
    saveGeometry_();
    QDialog::hideEvent(event);
}

// 标题条空白处按住 → 系统级窗口移动（顺滑、松手即停）；按钮不受影响
bool AssistantDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_titleBar && event->type() == QEvent::MouseButtonPress) {
        auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton && windowHandle()) {
            windowHandle()->startSystemMove();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void AssistantDialog::resizeEvent(QResizeEvent *event)
{
    QDialog::resizeEvent(event);
    positionPanelGrip();
}

void AssistantDialog::positionPanelGrip()
{
    if (m_grip)
        m_grip->setGeometry(width() - m_grip->width(), height() - m_grip->height(),
                            m_grip->width(), m_grip->height());
}

void AssistantDialog::closeEvent(QCloseEvent *event)
{
    saveGeometry_();
    QDialog::closeEvent(event);
}
