#include "knowledgemapwidget.h"

#include "cardstore.h"
#include "historystore.h"
#include "knowledgestore.h"
#include "mindmapstore.h"
#include "mindmapview.h"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>

// ===== KnowledgeMapWidget 实现（纯导图页；术语网已下线移除）=====

KnowledgeMapWidget::KnowledgeMapWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    // ---- 第 1 行：搜索 + 补全提取 + 放大 ----
    auto *top = new QHBoxLayout;
    top->setSpacing(6);
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(QStringLiteral("搜索节点…"));
    m_search->setClearButtonEnabled(true);
    m_search->setMaximumWidth(180); // 弹窗行内四控件同行：搜索框收窄，留足下拉宽度
    m_backfillBtn = new QPushButton(QStringLiteral("补全提取"), this);
    m_backfillBtn->setToolTip(QStringLiteral(
        "对\"已有内容总结但还没有知识点\"的视频批量运行云端抽取，"
        "完成后知识文档自动刷新（任务在队列中进行，可取消）"));
    m_zoomBtn = new QPushButton(QStringLiteral("放大"), this);
    m_zoomBtn->setToolTip(QStringLiteral("在大窗口中查看思维导图"));
    top->addWidget(m_search, 0);
    top->addWidget(m_backfillBtn);
    top->addWidget(m_zoomBtn);

    // ---- 选视频 + 生成导图（与上一行合并为同一行）----
    m_videoCombo = new QComboBox(this);
    m_videoCombo->setToolTip(QStringLiteral("选择要查看思维导图的视频"));
    m_videoCombo->setMinimumContentsLength(12); // 长文件名截中缀显示，防吃掉整行
    m_videoCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_generateBtn = new QPushButton(QStringLiteral("生成导图"), this);
    m_generateBtn->setToolTip(QStringLiteral(
        "对上方选中的视频运行云端生成 AI 思维导图（结合内容总结/知识点/知识卡片/断点），"
        "完成后本视图自动刷新；总结完成后也会自动追加生成任务"));
    top->addSpacing(8);
    top->addWidget(m_videoCombo, 1); // 下拉吃掉剩余宽度
    top->addWidget(m_generateBtn);
    lay->addLayout(top);

    // ---- 统计行 ----
    m_stats = new QLabel(this);
    m_stats->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
    lay->addWidget(m_stats);

    // ---- 导图画布 ----
    m_mapView = new MindMapView(this);
    lay->addWidget(m_mapView, 1);

    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &text) {
        m_filter = text.trimmed();
        m_mapView->setFilter(m_filter);
    });
    connect(m_backfillBtn, &QPushButton::clicked, this, &KnowledgeMapWidget::backfillRequested);
    connect(m_generateBtn, &QPushButton::clicked, this, [this]() {
        emit generateMindMapRequested(selectedVideoPath());
    });
    connect(m_zoomBtn, &QPushButton::clicked, this, &KnowledgeMapWidget::zoomRequested);
    connect(m_videoCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { refreshMindMap(); });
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
        if (p == selectedVideoPath())
            refreshMindMap();
    });

    refreshMindMap(); // 默认铺导图视图
}

void KnowledgeMapWidget::setVideoPaths(const QStringList &paths)
{
    const QString prev = selectedVideoPath();
    m_videoCombo->blockSignals(true);
    m_videoCombo->clear();
    for (const QString &p : paths)
        m_videoCombo->addItem(QFileInfo(p).fileName(), p);
    // 恢复原选中；无历史选中则跟当前播放视频
    int idx = prev.isEmpty() ? -1 : m_videoCombo->findData(prev);
    if (idx < 0 && !m_currentVideo.isEmpty())
        idx = m_videoCombo->findData(m_currentVideo);
    if (idx >= 0)
        m_videoCombo->setCurrentIndex(idx);
    m_videoCombo->blockSignals(false);
}

void KnowledgeMapWidget::setCurrentVideo(const QString &path)
{
    if (m_currentVideo == path)
        return;
    m_currentVideo = path;
    // 导图视图跟随当前播放视频（用户手动选过其它视频时同样跟随：打开新视频是明确意图）
    const int idx = m_videoCombo->findData(path);
    if (idx >= 0 && idx != m_videoCombo->currentIndex()) {
        m_videoCombo->setCurrentIndex(idx); // currentIndexChanged 触发 refreshMindMap
    } else {
        refreshMindMap();
    }
}

void KnowledgeMapWidget::setEmbedMode(bool embed)
{
    m_embed = embed;
    m_zoomBtn->setVisible(!embed);
}

QString KnowledgeMapWidget::selectedVideoPath() const
{
    return m_videoCombo->currentData().toString();
}

// 材料指纹与生成侧（TaskManager::beginMindMap）同口径：总结（size/mtime 失效校验）
// + 知识点数 + 分段卡数。指纹不一致 = 材料更新过，导图可能过时。
QString KnowledgeMapWidget::currentMaterialHash() const
{
    const QString path = selectedVideoPath();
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
    return MindMap::materialFingerprint(summary, KnowledgeStore::instance().countFor(path),
                                        CardStore::instance().countFor(path));
}

void KnowledgeMapWidget::refreshMindMap()
{
    const QString path = selectedVideoPath();
    if (path.isEmpty()) {
        m_mapView->clearMindMap(QStringLiteral("打开视频后即可生成思维导图"));
        m_stats->setText(QStringLiteral("还没有可生成导图的视频"));
        return;
    }
    MindMap::Node root;
    QString hash;
    if (!MindMapStore::instance().get(path, &root, &hash)) {
        m_mapView->clearMindMap(
            QStringLiteral("该视频还没有思维导图\n点「生成导图」（需先有内容总结或标签/卡片），"
                           "或右键空白处手动添加节点"));
        m_stats->setText(QStringLiteral("未生成：点「生成导图」用云端整理，或右键手动添加"));
        return;
    }
    m_mapView->showMindMap(path, QFileInfo(path).fileName(), root);
    const bool stale = !hash.isEmpty() && hash != currentMaterialHash();
    m_stats->setText(QStringLiteral("%1 · %2 个节点%3")
                         .arg(QFileInfo(path).fileName())
                         .arg(MindMap::nodeCount(root))
                         .arg(stale ? QStringLiteral("（材料已更新，可重新生成）") : QString()));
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
    const QString video = selectedVideoPath();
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
    const QString video = selectedVideoPath();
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
    const QString video = selectedVideoPath();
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
