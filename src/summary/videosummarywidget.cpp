#include "videosummarywidget.h"

#include "clipstore.h"
#include "logger.h"
#include "subtitlestore.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QTextBrowser>
#include <QVBoxLayout>

// ===== VideoSummaryWidget 实现 =====
// 只做展示：编辑「生成总结」发出 generateRequested → 主窗口把总结任务排进任务队列；
// 任务完成（finished/failed）后由主窗口调用 presentResult/presentError 回填。
// 「已识别字幕 至 X:XX / 总长 Y:YY」覆盖度标签让用户直观看到识别是否完整。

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

    m_title = new QLabel(QStringLiteral("未选择视频"), this);
    m_title->setWordWrap(true);
    lay->addWidget(m_title);

    m_coverage = new QLabel(this);
    m_coverage->setWordWrap(true);
    m_coverage->setStyleSheet(QStringLiteral("color:#777;"));
    m_coverage->hide();
    lay->addWidget(m_coverage);

    auto *btnRow = new QHBoxLayout;
    m_genBtn = new QPushButton(QStringLiteral("生成总结"), this);
    m_copyBtn = new QPushButton(QStringLiteral("复制"), this);
    m_exportBtn = new QPushButton(QStringLiteral("导出TXT"), this);
    btnRow->addWidget(m_genBtn);
    btnRow->addWidget(m_copyBtn);
    btnRow->addWidget(m_exportBtn);
    btnRow->addStretch();
    lay->addLayout(btnRow);

    // 结合断点画面：勾选后总结会抓取用户自设断点处的画面帧，交给视觉模型一起总结
    m_framesChk = new QCheckBox(QStringLiteral("结合断点画面（需先在断点管理中手动添加断点）"), this);
    m_framesChk->setChecked(true);
    lay->addWidget(m_framesChk);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(QStringLiteral("color:#aaa;"));
    lay->addWidget(m_status);

    m_view = new QTextBrowser(this);
    m_view->setOpenLinks(false);
    m_view->setPlaceholderText(
        QStringLiteral("给视频生成字幕之后，点「生成总结」用本地大模型产出结构化笔记。"));
    lay->addWidget(m_view, 1);

    // 点按钮 → 交给主窗口排进任务队列（等该视频字幕识别完整后再执行）
    connect(m_genBtn, &QPushButton::clicked, this, [this]() {
        if (!m_path.isEmpty())
            emit generateRequested(m_path, m_framesChk->isChecked());
    });
    // 断点变化时刷新画面开关可用性（无用户自设断点则该项不可用）
    connect(&ClipStore::instance(), &ClipStore::clipsChanged, this, [this](const QString &p) {
        if (p != m_path)
            return;
        int manual = 0;
        const auto clips = ClipStore::instance().clips(m_path);
        for (const Clip &c : clips)
            if (c.type == Clip::Manual)
                ++manual;
        m_framesChk->setEnabled(manual > 0);
        m_framesChk->setToolTip(manual > 0
                                    ? QStringLiteral("将抓取 %1 个断点处的画面一起总结").arg(manual)
                                    : QStringLiteral("当前视频没有用户自设断点"));
    });
    connect(m_copyBtn, &QPushButton::clicked, this, [this]() {
        if (!m_plainCache.isEmpty())
            QApplication::clipboard()->setText(m_plainCache);
    });
    connect(m_exportBtn, &QPushButton::clicked, this, [this]() {
        if (m_plainCache.isEmpty())
            return;
        QString suggested;
        if (!m_path.isEmpty())
            suggested = QFileInfo(m_path).completeBaseName() + QStringLiteral("_总结.txt");
        const QString f = QFileDialog::getSaveFileName(
            this, QStringLiteral("导出总结"), suggested, QStringLiteral("文本文件 (*.txt)"));
        if (!f.isEmpty()) {
            QFile file(f);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text))
                file.write(m_plainCache.toUtf8());
            Logger::instance().info(QStringLiteral("视频总结已导出：%1").arg(f));
        }
    });
    // 点击总结里的时间戳跳转播放
    connect(m_view, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        if (url.scheme() == QLatin1String("ms"))
            emit seekRequested(url.host().toLongLong() * 1000 + url.path().toLongLong());
    });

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
    // 切视频清空旧总结；按钮恢复可用（不再受旧视频排队/生成状态影响）
    m_view->clear();
    m_status->clear();
    m_plainCache.clear();
    m_copyBtn->setEnabled(false);
    m_exportBtn->setEnabled(false);
    m_genBtn->setEnabled(true);
    updateCoverage();
    // 刷新“结合断点画面”可用性（切换视频时无 clipsChanged 触发）
    {
        int manual = 0;
        const auto clips = ClipStore::instance().clips(m_path);
        for (const Clip &c : clips)
            if (c.type == Clip::Manual)
                ++manual;
        m_framesChk->setEnabled(manual > 0);
        m_framesChk->setToolTip(manual > 0
                                    ? QStringLiteral("将抓取 %1 个断点处的画面一起总结").arg(manual)
                                    : QStringLiteral("当前视频没有用户自设断点，请先在播放时点“＋在当前时刻添加断点”"));
    }
}

void VideoSummaryWidget::setGenerating(bool busy, const QString &info)
{
    m_genBtn->setEnabled(!busy);
    if (busy)
        m_status->setText(info.isEmpty() ? QStringLiteral("排队中…") : info);
    else
        m_status->clear();
}

void VideoSummaryWidget::presentResult(const QString &markdown)
{
    m_status->clear();
    m_genBtn->setEnabled(true);
    renderMarkdown(markdown);
}

void VideoSummaryWidget::presentError(const QString &reason)
{
    m_status->clear();
    m_genBtn->setEnabled(true);
    m_copyBtn->setEnabled(false);
    m_exportBtn->setEnabled(false);
    m_view->setHtml(
        QStringLiteral("<p style='color:#e08;'>总结生成失败：%1</p>").arg(reason.toHtmlEscaped()));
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

void VideoSummaryWidget::renderMarkdown(const QString &raw)
{
    m_plainCache = raw;
    m_view->setHtml(toSummaryHtml(raw));
    m_copyBtn->setEnabled(true);
    m_exportBtn->setEnabled(true);
}

QString VideoSummaryWidget::toSummaryHtml(const QString &raw)
{
    // 把 [HH:MM:SS] / [MM:SS] 时间戳转成可点击跳转的链接，其余纯文本以 pre-wrap 展示
    static const QRegularExpression re(
        QStringLiteral("\\[(\\d{1,2}):(\\d{2})(?::(\\d{2}))?\\]"));
    QString html;
    int last = 0;
    auto it = re.globalMatch(raw);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        html += raw.mid(last, m.capturedStart() - last).toHtmlEscaped();
        const int sec = m.captured(1).toInt() * 3600 + m.captured(2).toInt() * 60
                        + (m.captured(3).isEmpty() ? 0 : m.captured(3).toInt());
        html += QStringLiteral("<a href=\"ms://%1\">%2</a>")
                    .arg(sec)
                    .arg(m.captured(0).toHtmlEscaped());
        last = m.capturedEnd();
    }
    html += raw.mid(last).toHtmlEscaped();
    return QStringLiteral("<div style='white-space:pre-wrap;'>%1</div>").arg(html);
}