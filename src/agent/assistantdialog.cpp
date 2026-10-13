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

AssistantDialog::AssistantDialog(QWidget *parent)
    : QDialog(parent, Qt::Window | Qt::FramelessWindowHint) // 千问式无边框小窗（自绘标题条）
{
    setWindowTitle(QStringLiteral("AI 助手 — 知映"));
    // 置顶悬浮（千问小窗的灵魂：浮在视频上方边看边问）；记忆用户上次选择
    m_pinned = QSettings().value(QStringLiteral("assistant/alwaysOnTop"), true).toBool();
    setWindowFlag(Qt::WindowStaysOnTopHint, m_pinned);
    resize(440, 660);
    setMinimumSize(380, 520);
    const QByteArray geo = QSettings().value(QStringLiteral("assistant/windowGeometry2")).toByteArray();
    if (!geo.isEmpty())
        restoreGeometry(geo);

    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);
    rootLay->addWidget(buildTitleBar());

    // 分栏体：左=对话列（常驻），右=知识面板挂载点（并列态隐藏；合并时挂入）
    auto *split = new QSplitter(Qt::Horizontal, this);
    split->setChildrenCollapsible(false);
    split->addWidget(buildChatColumn(split));

    m_rightPlace = new QWidget(split);
    auto *rl = new QVBoxLayout(m_rightPlace);
    rl->setContentsMargins(4, 4, 4, 4);
    rl->setSpacing(4);
    m_knowledgeHint = new QLabel(
        QStringLiteral("知识面板已拆回独立知识窗口。\n点标题条「知识」重新合并到本窗口。"),
        m_rightPlace);
    m_knowledgeHint->setAlignment(Qt::AlignCenter);
    m_knowledgeHint->setWordWrap(true);
    m_knowledgeHint->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
    rl->addWidget(m_knowledgeHint, 1);
    m_knowledgeSlot = new QWidget(m_rightPlace);
    auto *sl = new QVBoxLayout(m_knowledgeSlot);
    sl->setContentsMargins(0, 0, 0, 0);
    rl->addWidget(m_knowledgeSlot, 1);
    m_rightPlace->hide(); // 默认：并列形态，知识在独立窗口

    split->addWidget(m_rightPlace);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setSizes({400, 700});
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

// 自绘标题条：拖动区（空白处按住移动窗口）+ 置顶 + 知识拉出/放回 + 最小化 + 关闭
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
    title->setStyleSheet(QStringLiteral("color:#E6E6E6; font-weight:bold;"));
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
    m_pinBtn = mkBtn(QStringLiteral("置顶"), QStringLiteral("窗口置顶开关（悬浮在视频上方边看边问）"));
    m_pinBtn->setCheckable(true);
    m_pinBtn->setChecked(m_pinned);
    connect(m_pinBtn, &QToolButton::clicked, this, [this](bool checked) {
        m_pinned = checked;
        QSettings().setValue(QStringLiteral("assistant/alwaysOnTop"), m_pinned);
        // 先立标记再改窗口标志：setWindowFlag 内部经 setParent 路径会**同步**发一次
        // 非自发 QHideEvent——标记设晚了防护完全罩不住，合并态点置顶会误拆知识面板
        m_pinFlip = true;
        setWindowFlag(Qt::WindowStaysOnTopHint, m_pinned);
        hide(); // 窗口标志变更需重建原生窗口：闪一下是 Qt 的固有代价
        show();
        m_pinFlip = false;
    });
    // 知识面板合并/拆分开关（与独立知识窗口两种形态；实际搬移由主窗口执行）
    m_kbBtn = mkBtn(QStringLiteral("知识"), QStringLiteral("合并/拆分知识面板：合并=知识视图并入本窗右侧；"
                                                          "拆分=知识回到独立窗口"));
    m_kbBtn->setCheckable(true);
    connect(m_kbBtn, &QToolButton::clicked, this, [this](bool checked) {
        emit knowledgeMergeRequested(checked);
    });
    auto *minBtn = mkBtn(QStringLiteral("—"), QStringLiteral("最小化"));
    connect(minBtn, &QToolButton::clicked, this, &QWidget::showMinimized);
    auto *closeBtn = mkBtn(QStringLiteral("✕"), QStringLiteral("关闭"));
    connect(closeBtn, &QToolButton::clicked, this, &QWidget::close);

    m_titleBar->installEventFilter(this); // 空白处按住拖动移动窗口
    return m_titleBar;
}

// 知识面板挂进本窗右侧（面板已由主窗口从知识窗口摘出；这里挂载并切分栏 UI）
void AssistantDialog::attachKnowledge(QWidget *w)
{
    if (!m_knowledgeSlot || !w)
        return;
    m_knowledgeSlot->layout()->addWidget(w);
    w->show();
    m_knowledgeHint->hide();
    m_knowledgeAttached = true;
    applyKnowledgeAttachedUi(true);
}

// 拆分：面板交还主窗口（放回独立知识窗口）；本窗回到纯对话小窗尺寸
void AssistantDialog::detachKnowledge()
{
    m_knowledgeAttached = false;
    if (m_knowledgeSlot->layout()) {
        while (m_knowledgeSlot->layout()->count() > 0) {
            QLayoutItem *it = m_knowledgeSlot->layout()->takeAt(0);
            if (it->widget())
                it->widget()->setParent(nullptr); // 所有权交还调用方
            delete it;
        }
    }
    m_rightPlace->hide();
    m_knowledgeHint->show();
    applyKnowledgeAttachedUi(false);
}

// 合并/拆分状态切换的窗口级 UI：尺寸/最小值/按钮勾选/右栏显隐
void AssistantDialog::applyKnowledgeAttachedUi(bool attached)
{
    if (m_kbBtn)
        m_kbBtn->setChecked(attached);
    if (attached) {
        m_rightPlace->show();
        // 合并态最小宽度无条件设置（此前只在"当前不足 960"分支里设：先拉宽再合并
        // 仍可把窗口缩到右栏不可用）
        setMinimumSize(960, 560);
        if (width() < 960)
            resize(qMax(1120, width()), qMax(640, height()));
    } else {
        m_rightPlace->hide();
        if (width() > 640) {
            setMinimumSize(380, 520);
            resize(440, qMax(560, height()));
        }
    }
    positionPanelGrip();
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
        QStringLiteral("生成思维导图"), QStringLiteral("搜索字幕")
    };
    for (const QString &text : chips) {
        auto *btn = new QPushButton(text, col);
        btn->setStyleSheet(QStringLiteral("QPushButton { font-size:12px; padding:2px 8px; }"));
        // NoFocus：点击后焦点回输入框，防止回车/空格误触按钮（暂停/发送切换的同类坑）
        btn->setFocusPolicy(Qt::NoFocus);
        connect(btn, &QPushButton::clicked, this, [this, text] {
            if (text == QLatin1String("搜索字幕")) {
                // 搜索必须有具体关键词：直接提交"搜索字幕"只会搜"字幕"两个字、
                // 必然空手而归。改为填入半句让用户补全（不发送）。
                if (!m_busy) {
                    m_input->setText(QStringLiteral("搜一下 "));
                    m_input->setFocus();
                }
                return;
            }
            submitPreset(text);
        });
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
                         "标成断点」「搜一下 二叉树」「跳到 12:30」，或就视频内容向我提问。") });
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
    // 合并状态下关窗：自动拆分（知识面板回独立窗口并显示，防滞留在隐藏窗里）。
    // 两种不算真关闭的情况跳过：置顶切换的 hide/show 过程（m_pinFlip）；
    // 最小化——最小化也发 hide 事件，拆分会凭空弹出独立知识窗口，恢复后右栏却空了。
    if (m_knowledgeAttached && !m_pinFlip && !event->spontaneous() && !isMinimized())
        emit knowledgeMergeRequested(false);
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
