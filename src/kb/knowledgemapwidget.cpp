#include "knowledgemapwidget.h"

#include "cardstore.h"
#include "clipstore.h"
#include "historystore.h"
#include "knowledgestore.h"
#include "mindmapstore.h"
#include "mindmapview.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpression>
#include <QVBoxLayout>

// ===== KnowledgeMapWidget 实现（纯导图查看窗；操作控件已按 2026-10-18 用户定案拆除，
//        生成/补全走 AI 助手对话，本类只做跟随展示与右键手动编辑）=====

KnowledgeMapWidget::KnowledgeMapWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    // ---- 统计行 ----
    m_stats = new QLabel(this);
    m_stats->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
    lay->addWidget(m_stats);

    // ---- 导图画布 ----
    m_mapView = new MindMapView(this);
    lay->addWidget(m_mapView, 1);

    connect(m_mapView, &MindMapView::leafClicked, this, &KnowledgeMapWidget::jumpRequested);
    // 手动编辑：视图发请求 → 输入对话框 → 读改写 MindMapStore（changed 信号自动重渲染）
    connect(m_mapView, &MindMapView::nodeAddRequested, this,
            &KnowledgeMapWidget::addNodeUnder);
    connect(m_mapView, &MindMapView::nodeRenameRequested, this,
            &KnowledgeMapWidget::renameNodeAt);
    connect(m_mapView, &MindMapView::nodeDeleteRequested, this,
            &KnowledgeMapWidget::deleteNodeAt);
    // 导图落库/删除 → 若正在看该视频的导图则自动刷新
    connect(&MindMapStore::instance(), &MindMapStore::changed, this, [this](const QString &p) {
        if (p == currentVideoPath())
            refreshMindMap();
    });

    refreshMindMap(); // 默认铺导图视图
}

void KnowledgeMapWidget::setCurrentVideo(const QString &path)
{
    if (m_currentVideo == path)
        return;
    m_currentVideo = path;
    refreshMindMap();
}

QString KnowledgeMapWidget::currentVideoPath() const
{
    return m_currentVideo;
}

// 材料指纹与生成侧（TaskManager::beginMindMap）同口径：总结（size/mtime 失效校验）
// + 知识点数 + 分段卡数 + 断点标签摘要。指纹不一致 = 材料更新过，导图可能过时。
QString KnowledgeMapWidget::currentMaterialHash() const
{
    const QString path = currentVideoPath();
    QString summary;
    if (!path.isEmpty()) {
        qint64 size = 0, mtime = 0;
        if (HistoryStore::instance().summaryTextFor(path, &summary, &size, &mtime)) {
            const QFileInfo fi(path);
            if (!fi.exists() || fi.size() != size
                || fi.lastModified().toMSecsSinceEpoch() != mtime)
                summary.clear();
        }
    }
    // 断点标签摘要（与生成侧逐字同构；内存无缓存时先从库载入）
    ClipStore::instance().loadClips(path);
    QString clipDigest;
    for (const Clip &c : ClipStore::instance().clips(path))
        if (!c.label.trimmed().isEmpty())
            clipDigest += QStringLiteral("%1|%2;").arg(c.start).arg(c.label.trimmed());
    return MindMap::materialFingerprint(summary, KnowledgeStore::instance().countFor(path),
                                        CardStore::instance().countFor(path), clipDigest);
}

void KnowledgeMapWidget::refreshMindMap()
{
    const QString path = currentVideoPath();
    if (path.isEmpty()) {
        m_mapView->clearMindMap(QStringLiteral("打开视频后即可查看思维导图"));
        m_stats->setText(QStringLiteral("还没有正在播放的视频"));
        return;
    }
    MindMap::Node root;
    QString hash;
    if (!MindMapStore::instance().get(path, &root, &hash)) {
        m_mapView->clearMindMap(
            QStringLiteral("该视频还没有思维导图\n对 AI 助手说「生成思维导图」，"
                           "或右键空白处手动添加节点"));
        m_stats->setText(QStringLiteral("未生成：对 AI 助手说「生成思维导图」，或右键手动添加"));
        return;
    }
    m_mapView->showMindMap(path, QFileInfo(path).fileName(), root);
    const bool stale = !hash.isEmpty() && hash != currentMaterialHash();
    m_stats->setText(QStringLiteral("%1 · %2 个节点%3")
                         .arg(QFileInfo(path).fileName())
                         .arg(MindMap::nodeCount(root))
                         .arg(stale ? QStringLiteral("（材料已更新，可对 AI 助手说「生成思维导图」刷新）")
                                    : QString()));
}

// ---- 手动编辑（视图右键 → 对话框 → 读改写 store；changed 信号自动刷新视图）----

// 从标题解析可选的前缀时间（"12:30 二叉树性质" → startMs+标题），带时间即成可跳转内容点
bool parseLeadingTime(const QString &text, qint64 *startMs, QString *title)
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(\\d{1,2}:\\d{2}(?::\\d{2})?)\\s+(.+)$"));
    const QRegularExpressionMatch m = re.match(text);
    if (!m.hasMatch())
        return false;
    qint64 sec = 0;
    const QStringList parts = m.captured(1).split(QLatin1Char(':'));
    for (const QString &p : parts)
        sec = sec * 60 + p.toLongLong();
    *startMs = sec * 1000;
    *title = m.captured(2).trimmed();
    return true;
}

void KnowledgeMapWidget::addNodeUnder(const QString &parentPath)
{
    const QString video = currentVideoPath();
    if (video.isEmpty())
        return;
    bool ok = false;
    const QString text = QInputDialog::getText(
        this, QStringLiteral("添加节点"),
        QStringLiteral("节点标题（可带时间前缀，如「12:30 二叉树性质」→ 叶子可点击跳转；"
                       "不带时间即模块分支）："),
        QLineEdit::Normal, QString(), &ok);
    if (!ok || text.trimmed().isEmpty())
        return;

    MindMap::Node root;
    QString hash;
    const bool existed = MindMapStore::instance().get(video, &root, &hash);
    if (!existed) {
        // 还没有导图：从零建树（根=视频名），hash 用当前材料指纹（过时检测口径一致）
        root.title = QFileInfo(video).completeBaseName();
        hash = currentMaterialHash();
    }
    MindMap::Node *parent = MindMap::nodeAt(root, parentPath);
    if (!parent)
        parent = &root; // 路径失效（重排后）：兜底挂根下
    MindMap::Node n;
    n.source = MindMap::Manual;
    qint64 ts = -1;
    if (parseLeadingTime(text.trimmed(), &ts, &n.title))
        n.startMs = ts;
    else
        n.title = text.trimmed();
    parent->children.append(n);
    MindMapStore::instance().set(video, root, hash);
}

void KnowledgeMapWidget::renameNodeAt(const QString &nodePath, const QString &oldTitle)
{
    const QString video = currentVideoPath();
    if (video.isEmpty())
        return;
    bool ok = false;
    const QString title = QInputDialog::getText(this, QStringLiteral("重命名节点"),
                                                QStringLiteral("新标题："), QLineEdit::Normal,
                                                oldTitle, &ok);
    if (!ok || title.trimmed().isEmpty())
        return;
    MindMap::Node root;
    QString hash;
    if (!MindMapStore::instance().get(video, &root, &hash))
        return;
    MindMap::Node *node = MindMap::nodeAt(root, nodePath);
    if (!node)
        return;
    node->title = title.trimmed();
    MindMapStore::instance().set(video, root, hash);
}

void KnowledgeMapWidget::deleteNodeAt(const QString &nodePath)
{
    const QString video = currentVideoPath();
    if (video.isEmpty())
        return;
    MindMap::Node root;
    QString hash;
    if (!MindMapStore::instance().get(video, &root, &hash))
        return;
    if (!MindMap::removeNode(root, nodePath))
        return; // 根/坏路径：不可删
    MindMapStore::instance().set(video, root, hash);
}
