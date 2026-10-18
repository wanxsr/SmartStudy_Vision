#include "videosummarywidget.h"

#include "framegrabber.h"
#include "mdrender.h"
#include "subtitlestore.h"

#include <QFileInfo>
#include <QLabel>
#include <QScrollBar>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>

// ===== VideoSummaryWidget 实现 =====
// 纯展示：Markdown 渲染视图（与知识文档共用 MdRender，同一规范源同一渲染口径）。
// 生成/编辑一律走左侧 AI 对话（用户定案：面板不放操作控件）。

namespace {

QString hms(qint64 sec)
{
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

} // namespace

VideoSummaryWidget::VideoSummaryWidget(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
}

void VideoSummaryWidget::buildUi()
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(6);

    // 头部信息条（"当前视频：…"/"已识别字幕 至 …"）：右对齐两行，不放本页布局——
    // KnowledgeHubWidget 经 headerWidget() 取走设为页签行右侧角落部件（总览/知识文档共用）。
    m_header = new QWidget(this);
    auto *hl = new QVBoxLayout(m_header);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(1);

    m_title = new QLabel(QStringLiteral("未选择视频"), m_header);
    m_title->setWordWrap(true);
    m_title->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    hl->addWidget(m_title, 0, Qt::AlignRight | Qt::AlignVCenter);

    m_coverage = new QLabel(m_header);
    m_coverage->setWordWrap(true);
    m_coverage->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_coverage->setStyleSheet(QStringLiteral("color:#777;"));
    m_coverage->hide();
    hl->addWidget(m_coverage, 0, Qt::AlignRight | Qt::AlignVCenter);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(QStringLiteral("color:#aaa;"));
    m_status->hide();
    lay->addWidget(m_status);

    // 内容区：Markdown 渲染视图（时间戳锚点/zhiying 链接可点）
    m_view = new QTextBrowser(this);
    m_view->setOpenLinks(false);
    m_view->setStyleSheet(QStringLiteral(
        "QTextBrowser { background:#262626; border:1px solid #444444; border-radius:4px;"
        " padding:8px; font-size:13px; }"));
    m_view->setPlaceholderText(
        QStringLiteral("对左侧助手说「生成内容总结」，即可为当前视频产出结构化笔记。"));
    connect(m_view, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        const QString frag = url.fragment();
        if (frag.startsWith(QStringLiteral("t=")))
            emit seekRequested(qint64(frag.mid(2).toDouble() * 1000));
    });
    lay->addWidget(m_view, 1);

    // 字幕持续写入时刷新覆盖度：正在识别中看到进度增长
    connect(&SubtitleStore::instance(), &SubtitleStore::cuesChanged, this,
            [this](const QString &path) {
                if (path == m_path)
                    updateCoverage();
            });
}

void VideoSummaryWidget::setVideo(const QString &path, qint64 durationMs)
{
    if (m_path == path && m_durationMs == durationMs)
        return;
    m_path = path;
    m_durationMs = durationMs;
    m_title->setText(path.isEmpty()
                         ? QStringLiteral("未选择视频")
                         : QStringLiteral("当前视频：%1").arg(QFileInfo(path).fileName()));
    m_savedText.clear();
    m_streamText.clear();
    renderCurrent();
    m_status->clear();
    updateCoverage();
}

void VideoSummaryWidget::setGenerating(bool busy, const QString &info)
{
    if (busy)
        m_status->setText(info.isEmpty() ? QStringLiteral("排队中…") : info);
    else
        m_status->clear();
}

void VideoSummaryWidget::presentResult(const QString &markdown)
{
    m_status->clear();
    m_savedText = markdown; // 任务成稿即库内成稿（主窗口 persistSummary 落库）
    m_streamText.clear();
    renderCurrent();
}

// 流式增量（markdown = 已累积到当前的全文）：渲染视图逐次重绘（TaskManager 400ms
// 节流保证频率）；贴底跟随，用户上翻则保持位置。
void VideoSummaryWidget::presentPartial(const QString &markdown)
{
    if (markdown.isEmpty())
        return;
    m_streamText = markdown;
    QScrollBar *bar = m_view->verticalScrollBar();
    const bool atBottom = bar->value() >= bar->maximum() - 40;
    m_view->setHtml(MdRender::toHtml(markdown, FrameGrabber::thumbDirFor(m_path)));
    if (atBottom)
        bar->setValue(bar->maximum());
}

void VideoSummaryWidget::presentError(const QString &reason)
{
    // 流式生成中途被取消/失败：半截内容保留在渲染区（m_streamText），只把原因写进状态行。
    // 不落库——总结只在任务成功时才写 history.db。
    m_status->setText(QStringLiteral("%1（可对助手说「生成内容总结」重新生成）").arg(reason));
}

void VideoSummaryWidget::updateCoverage()
{
    if (m_path.isEmpty() || m_durationMs <= 0) {
        m_coverage->clear();
        m_coverage->hide();
        return;
    }
    qint64 lastEnd = 0;
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(m_path);
    for (const Subtitle::Cue &c : cues)
        if (c.end > lastEnd)
            lastEnd = c.end;
    if (lastEnd <= 0) {
        m_coverage->clear();
        m_coverage->hide();
        return;
    }
    const qint64 lastSec = lastEnd / 1000;
    const qint64 durSec = m_durationMs / 1000;
    QString text = QStringLiteral("已识别字幕 至 %1 / 总长 %2").arg(hms(lastSec), hms(durSec));
    if (lastSec + 30 < durSec)
        text += QStringLiteral("（识别未完整）");
    m_coverage->setText(text);
    m_coverage->show();
}

// 渲染当前基线：有流式半成品 → 渲染半成品；否则渲染库内成稿（可能为空 → 占位提示）
void VideoSummaryWidget::renderCurrent()
{
    const QString &text = !m_streamText.isEmpty() ? m_streamText : m_savedText;
    if (text.trimmed().isEmpty()) {
        m_view->clear();
        return;
    }
    m_view->setHtml(MdRender::toHtml(text, FrameGrabber::thumbDirFor(m_path)));
}
