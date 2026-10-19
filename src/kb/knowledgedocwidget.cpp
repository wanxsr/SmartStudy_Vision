#include "knowledgedocwidget.h"

#include "cardstore.h"
#include "docassetstore.h"
#include "docexporter.h"
#include "framegrabber.h"
#include "historystore.h"
#include "knowledgestore.h"
#include "mdrender.h"
#include "mindmapstore.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>

// ===== KnowledgeDocWidget：组稿渲染由 MdRender 承担（表格/代码块/图片/callout/链接），
//       本类只做容器、数据接线与资源基目录（缩略图目录）供给 =====

KnowledgeDocWidget::KnowledgeDocWidget(QWidget *parent)
    : QWidget(parent)
{
    buildUi();

    // 数据变化自动重渲染（总结成稿无信号，主窗口落库后显式 refresh）
    connect(&CardStore::instance(), &CardStore::changed, this,
            [this](const QString &p) { if (p == m_path) refresh(); });
    connect(&KnowledgeStore::instance(), &KnowledgeStore::changed, this,
            [this]() { refresh(); });
    connect(&MindMapStore::instance(), &MindMapStore::changed, this,
            [this](const QString &p) { if (p == m_path) refresh(); });
    // 关键画面/自测题也进文档（DocExport::buildDocument 消费 DocAssetStore）——
    // 不接 changed 的话这两类任务完成后文档页不刷新，回执却说"知识文档已更新"
    connect(&DocAssetStore::instance(), &DocAssetStore::changed, this,
            [this](const QString &p) { if (p == m_path) refresh(); });

    setVideo(QString());
}

void KnowledgeDocWidget::buildUi()
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    lay->setSpacing(4);

    // ---- 工具行：生成/更新 · 导图 · 高级编辑 · 导出（文档 .md / 笔记库）----
    auto *tools = new QHBoxLayout;
    tools->setSpacing(4);
    m_generateBtn = new QPushButton(QStringLiteral("生成/更新文档"), this);
    m_generateBtn->setToolTip(QStringLiteral(
        "检查该视频缺失的知识材料（总结/卡片/知识点/导图）并入队云端生成；"
        "已有材料不重跑，完成后本文档自动更新。也可以直接对左侧助手说。"));
    connect(m_generateBtn, &QPushButton::clicked, this,
            [this] { emit generateRequested(m_path); });
    m_mapBtn = new QPushButton(QStringLiteral("导图"), this);
    m_mapBtn->setToolTip(QStringLiteral("弹出知识地图大窗（AI 思维导图，可折叠/搜索/跳转）"));
    connect(m_mapBtn, &QPushButton::clicked, this, &KnowledgeDocWidget::mindMapRequested);
    m_editBtn = new QPushButton(QStringLiteral("高级编辑"), this);
    m_editBtn->setToolTip(QStringLiteral("弹出知识点管理表（批量增删改；日常维护对左侧助手说即可）"));
    connect(m_editBtn, &QPushButton::clicked, this, &KnowledgeDocWidget::advancedEditRequested);
    m_exportDocBtn = new QPushButton(QStringLiteral("导出 .md"), this);
    m_exportDocBtn->setToolTip(QStringLiteral("把本文档导出为单个 Markdown 文件"));
    connect(m_exportDocBtn, &QPushButton::clicked, this,
            [this] { emit exportDocRequested(m_path); });
    m_exportObsidianBtn = new QPushButton(QStringLiteral("笔记库"), this);
    m_exportObsidianBtn->setToolTip(QStringLiteral(
        "知识卡片增量同步到 Markdown 笔记库（兼容 Obsidian 等笔记软件）"));
    connect(m_exportObsidianBtn, &QPushButton::clicked, this,
            [this] { emit exportObsidianRequested(m_path); });
    tools->addWidget(m_generateBtn);
    tools->addWidget(m_mapBtn);
    tools->addWidget(m_editBtn);
    tools->addStretch(1);
    tools->addWidget(m_exportDocBtn);
    tools->addWidget(m_exportObsidianBtn);
    lay->addLayout(tools);

    // ---- 统计行 ----
    m_stats = new QLabel(this);
    m_stats->setStyleSheet(QStringLiteral("color:#9E9E9E; font-size:12px;"));
    lay->addWidget(m_stats);

    // ---- 文档渲染区 ----
    m_view = new QTextBrowser(this);
    m_view->setOpenLinks(false);
    m_view->setStyleSheet(QStringLiteral(
        "QTextBrowser { background:#262626; border:1px solid #444444; border-radius:4px;"
        " padding:8px; font-size:13px; }"));
    connect(m_view, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        const QString frag = url.fragment();
        if (frag.startsWith(QStringLiteral("t="))) {
            emit seekRequested(qint64(frag.mid(2).toDouble() * 1000));
            return;
        }
        // zhiying://open?video=…&t=… 等外链：交主窗口 openJumpUrl（协议解析现成）
        if (!url.toString().isEmpty())
            emit linkActivated(url.toString());
    });
    lay->addWidget(m_view, 1);
}

void KnowledgeDocWidget::setVideo(const QString &path)
{
    if (m_path == path)
        return;
    m_path = path;
    refresh();
}

void KnowledgeDocWidget::refresh()
{
    const bool hasVideo = !m_path.isEmpty();
    m_generateBtn->setEnabled(hasVideo);
    m_mapBtn->setEnabled(hasVideo);
    m_editBtn->setEnabled(hasVideo);
    m_exportDocBtn->setEnabled(hasVideo);
    m_exportObsidianBtn->setEnabled(hasVideo);
    if (!hasVideo) {
        m_stats->setText(QString());
        m_view->setHtml(QStringLiteral(
            "<p style=\"color:#9E9E9E;\">打开视频后，这里会展示它的知识文档"
            "（内容总结 / 知识卡片 / 知识点索引 / 知识地图）。</p>"));
        return;
    }

    const DocExport::Content doc = DocExport::buildDocument(m_path);
    m_hasContent = doc.hasContent;
    if (!doc.hasContent) {
        m_stats->setText(QStringLiteral("还没有知识材料"));
        m_view->setHtml(QStringLiteral(
            "<p style=\"color:#9E9E9E;\">该视频还没有知识材料。点「生成/更新文档」，"
            "或直接对左侧助手说「帮我整理这门课」。</p>"));
        return;
    }
    // 统计行：材料齐备度
    QStringList parts;
    QString sum;
    if (HistoryStore::instance().summaryTextFor(m_path, &sum, nullptr, nullptr)
        && !sum.trimmed().isEmpty())
        parts << QStringLiteral("总结✓");
    const int cards = CardStore::instance().countFor(m_path);
    if (cards > 0)
        parts << QStringLiteral("卡片%1").arg(cards);
    const int points = KnowledgeStore::instance().countFor(m_path);
    if (points > 0)
        parts << QStringLiteral("知识点%1").arg(points);
    MindMap::Node root;
    if (MindMapStore::instance().get(m_path, &root))
        parts << QStringLiteral("导图✓");
    m_stats->setText(parts.isEmpty() ? QString()
                                     : QStringLiteral("材料：%1").arg(parts.join(QStringLiteral(" · "))));
    // baseDir=缩略图目录：规范源里的相对图片引用（thumbs/…）在此解析
    m_view->setHtml(MdRender::toHtml(doc.markdown, FrameGrabber::thumbDirFor(m_path)));
    m_view->verticalScrollBar()->setValue(0);
}
