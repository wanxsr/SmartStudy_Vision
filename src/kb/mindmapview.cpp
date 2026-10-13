#include "mindmapview.h"

#include "mediautils.h"
#include "theme.h"

#include <QContextMenuEvent>
#include <QGraphicsItem>
#include <QGraphicsSceneEvent>
#include <QGraphicsTextItem>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <algorithm>

// ===== MindMapView 实现：节点项与场景构建（仅思维导图；术语网已下线移除）=====

namespace {

// 画布配色（深色主题一致；节点语义色走 Theme）
QColor canvasBg() { return QColor(QStringLiteral("#242424")); }
QColor edgeColor() { return QColor(QStringLiteral("#4A4A4A")); }
QColor nodeFill() { return QColor(QStringLiteral("#2E2E2E")); }
QColor nodeBorder() { return QColor(QStringLiteral("#5A5A5A")); }
QColor branchFill() { return QColor(QStringLiteral("#3A3A3A")); }
QColor textMain() { return QColor(QStringLiteral("#E6E6E6")); }
QColor textDim() { return QColor(0x9E, 0x9E, 0x9E); }

// 节点尺寸（与 MindMap::LayoutParams 默认值一致，叶子/分支同宽根加大）
constexpr qreal kNodeW = 168;
constexpr qreal kNodeH = 32;
constexpr qreal kRootW = 200;
constexpr qreal kRootH = 44;

// 来源色：知识点=强调蓝 / 卡片=成功绿 / 断点=告警橙 / 总结=金 / 手动=紫
QColor sourceColor(int source)
{
    switch (source) {
    case MindMap::Card:
        return Theme::colorSuccess();
    case MindMap::Clip:
        return Theme::colorWarning();
    case MindMap::Summary:
        return Theme::colorGold();
    case MindMap::Manual:
        return QColor(QStringLiteral("#AB47BC")); // 手动补充（与 AI 断点紫同族）
    case MindMap::Point:
    default:
        return Theme::colorAccent();
    }
}

} // namespace

// ---- 节点项：圆角矩形（根/分支/叶子）----
class MapNodeItem : public QGraphicsItem
{
    friend class MindMapView; // 视图回调/过滤需访问私有字段（m_title 等）

public:
    enum Kind { Root, Branch, Leaf };

    // 树节点：pos 为节点中心（场景坐标）
    MapNodeItem(MindMapView *view, Kind kind, const QString &title, const QString &timeText,
                const QColor &dot, const QPointF &center, const QString &tip)
        : m_view(view), m_kind(kind), m_title(title), m_time(timeText), m_dot(dot)
    {
        setToolTip(tip);
        setAcceptHoverEvents(true);
        const bool isRoot = kind == Root;
        m_w = isRoot ? kRootW : kNodeW;
        m_h = isRoot ? kRootH : kNodeH;
        setPos(center.x() - m_w / 2, center.y() - m_h / 2);
    }

    QRectF boundingRect() const override
    {
        return QRectF(-2, -2, m_w + 4, m_h + 4);
    }

    void paint(QPainter *p, const QStyleOptionGraphicsItem *, QWidget *) override
    {
        p->setRenderHint(QPainter::Antialiasing);

        const QColor fill = m_kind == Root ? Theme::colorAccent()
                            : m_kind == Branch ? branchFill()
                                               : nodeFill();
        const QColor border = m_hover ? Theme::colorAccent().lighter(130) : nodeBorder();
        p->setPen(QPen(border, m_kind == Root ? 0 : 1.2));
        p->setBrush(fill);
        p->drawRoundedRect(QRectF(0, 0, m_w, m_h), 6, 6);

        QFont f = p->font();
        f.setPixelSize(m_kind == Root ? 14 : 12);
        if (m_kind == Root)
            f.setBold(true);
        p->setFont(f);
        QFontMetrics fm(f);

        const qreal textW = m_w - 14;
        if (m_kind == Leaf) {
            // 叶子：来源色点 + 标题 + 右侧时间（有则显示）
            qreal x = 8;
            if (m_dot.isValid()) {
                p->setPen(Qt::NoPen);
                p->setBrush(m_dot);
                p->drawEllipse(QPointF(x + 3, m_h / 2), 3, 3);
                x += 10;
            }
            const qreal timeW = m_time.isEmpty() ? 0 : fm.horizontalAdvance(m_time) + 6;
            p->setPen(QPen(textMain()));
            p->drawText(QRectF(x, 0, m_w - x - 6 - timeW, m_h),
                        Qt::AlignVCenter | Qt::AlignLeft,
                        fm.elidedText(m_title, Qt::ElideRight, int(m_w - x - 6 - timeW)));
            if (!m_time.isEmpty()) {
                p->setPen(QPen(textDim()));
                p->drawText(QRectF(m_w - 6 - timeW, 0, timeW, m_h),
                            Qt::AlignVCenter | Qt::AlignRight, m_time);
            }
            return;
        }
        if (m_kind == Branch && m_hasKids) {
            // 可折叠分支：子树侧画折叠柄（展开=−/收起=+），标题避让柄与计数
            const qreal hx = m_childSide >= 0 ? m_w - 9 : 9; // 柄圆心 x
            const qreal tw = m_w - 40;
            p->setPen(QPen(textMain()));
            p->drawText(QRectF(m_childSide >= 0 ? 7 : m_w - 7 - tw, 0, tw, m_h),
                        Qt::AlignVCenter | Qt::AlignHCenter,
                        fm.elidedText(m_title, Qt::ElideRight, int(tw)));
            p->setPen(QPen(m_collapsed ? Theme::colorAccent() : nodeBorder(),
                           m_collapsed ? 1.4 : 1.0));
            p->setBrush(m_collapsed ? nodeFill() : branchFill());
            p->drawEllipse(QPointF(hx, m_h / 2), 6, 6);
            QFont hf = p->font();
            hf.setPixelSize(10);
            p->setFont(hf);
            p->setPen(QPen(m_collapsed ? Theme::colorAccent().lighter(140) : textMain()));
            p->drawText(QRectF(hx - 6, m_h / 2 - 7, 12, 14), Qt::AlignCenter,
                        m_collapsed ? QStringLiteral("+") : QStringLiteral("-"));
            if (m_collapsed && m_hidden > 0) {
                // 收起时在柄旁灰字标注隐藏的后代数
                p->setFont(f);
                p->setPen(QPen(textDim()));
                const QString cnt = QString::number(m_hidden);
                const qreal cw = fm.horizontalAdvance(cnt) + 4;
                p->drawText(QRectF(m_childSide >= 0 ? hx - 9 - cw : hx + 9, 0, cw, m_h),
                            Qt::AlignVCenter | (m_childSide >= 0 ? Qt::AlignRight : Qt::AlignLeft),
                            cnt);
            }
            return;
        }
        p->setPen(QPen(m_kind == Root ? QColor(Qt::white) : textMain()));
        p->drawText(QRectF(7, 0, textW, m_h), Qt::AlignVCenter | Qt::AlignHCenter,
                    fm.elidedText(m_title, Qt::ElideRight, int(textW)));
    }

protected:
    void hoverEnterEvent(QGraphicsSceneHoverEvent *) override
    {
        m_hover = true;
        update();
    }
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *) override
    {
        m_hover = false;
        update();
    }
    void mousePressEvent(QGraphicsSceneMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton) {
            if (m_kind == Leaf)
                m_view->handleLeafClick(m_startMs);
            else if (m_kind == Branch && m_hasKids)
                m_view->handleBranchToggle(m_nodePath); // 分支点击=折叠/展开子树
            e->accept();
            return;
        }
        QGraphicsItem::mousePressEvent(e);
    }

public:
    // 叶子/分支回填点击数据（创建后由场景构建处设置）
    qint64 m_startMs = -1;
    qreal m_w = 0, m_h = 0;
    bool m_hover = false;
    // 分支折叠（仅 Branch 用；rebuildTree 场景构建处回填）
    QString m_nodePath;     // 子树路径（折叠状态键，跨重排稳定）
    int m_childSide = 0;    // 子树方向 ±1（折叠柄画在该侧）
    int m_hidden = 0;       // 后代数（折叠计数标注/tooltip）
    bool m_hasKids = false; // 有子树 → 画折叠柄、点击折叠/展开
    bool m_collapsed = false; // 当前处于折叠态（柄显示 + 号）

private:
    MindMapView *m_view;
    Kind m_kind;
    QString m_title;
    QString m_time; // 叶子右上角时间
    QColor m_dot;   // 叶子来源色点（无效=不画）
};

// ---- 视图 ----

MindMapView::MindMapView(QWidget *parent)
    : QGraphicsView(parent)
{
    setScene(new QGraphicsScene(this));
    setBackgroundBrush(canvasBg());
    setDragMode(QGraphicsView::ScrollHandDrag);
    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    setRenderHint(QPainter::Antialiasing);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
}

void MindMapView::showMindMap(const QString &path, const QString &videoName,
                              const MindMap::Node &root)
{
    // 换视频复位折叠——折叠键是子树下标路径（"0.1.2"），跨视频沿用会把 A 的折叠
    // 错误套在 B 的同下标分支上。同路径重铺（手动编辑/重新生成后刷新）保留折叠。
    if (m_path != path)
        m_collapsed.clear();
    m_path = path;
    m_videoName = videoName;
    m_firstFitDone = false;
    m_root = root; // 折叠/展开重排要用原树
    rebuildTree();
    applyFilter();
    fitToFit();
}

void MindMapView::clearMindMap(const QString &hint)
{
    m_path.clear();
    m_videoName.clear();
    m_firstFitDone = false;
    m_root = MindMap::Node();
    m_collapsed.clear();
    scene()->clear();
    if (!hint.isEmpty())
        scene()->addText(hint, QFont())->setDefaultTextColor(textDim());
}

void MindMapView::setFilter(const QString &text)
{
    if (m_filter == text)
        return;
    m_filter = text;
    rebuildTree(); // 过滤中临时全展开（清掉过滤词即恢复原折叠状态）
    applyFilter();
}

void MindMapView::applyFilter()
{
    if (!scene())
        return;
    const bool filtering = !m_filter.trimmed().isEmpty();
    for (QGraphicsItem *it : scene()->items()) {
        auto *node = dynamic_cast<MapNodeItem *>(it);
        if (!node)
            continue; // 连线/空态文字不过滤
        if (!filtering) {
            node->setOpacity(1.0);
            continue;
        }
        const bool hit = node->m_title.contains(m_filter.trimmed(), Qt::CaseInsensitive);
        node->setOpacity(hit ? 1.0 : 0.18);
    }
}

void MindMapView::fitToFit()
{
    if (!scene())
        return;
    QRectF sr = scene()->itemsBoundingRect();
    if (sr.isEmpty())
        return;
    if (viewport()->width() < 50 || viewport()->height() < 50)
        return; // 尚未拿到真实尺寸：等 resizeEvent 再适应
    sr.adjust(-20, -20, 20, 20);
    m_firstFitDone = true;
    const QRectF vr = viewport()->rect();
    resetTransform();
    if (sr.width() < vr.width() && sr.height() < vr.height()) {
        centerOn(sr.center()); // 场景比视口小：不放大失真，只居中
        return;
    }
    fitInView(sr, Qt::KeepAspectRatio);
}

void MindMapView::handleLeafClick(qint64 startMs)
{
    if (startMs < 0 || m_path.isEmpty())
        return;
    emit leafClicked(m_path, startMs);
}

// 右键菜单：节点上 = 添加子节点/重命名/删除（根只可加）；空白 = 加到根下。
// store 写回由宿主（KnowledgeMapWidget）完成——视图只发请求，保持渲染/数据分离。
void MindMapView::contextMenuEvent(QContextMenuEvent *event)
{
    MapNodeItem *node = nullptr;
    if (QGraphicsItem *it = itemAt(event->pos()))
        node = dynamic_cast<MapNodeItem *>(it);

    QMenu menu(this);
    const QString target = node ? node->m_nodePath : QStringLiteral("0");
    if (!node || node->m_kind == MapNodeItem::Root) {
        QAction *add = menu.addAction(QStringLiteral("添加子节点"));
        if (connect(add, &QAction::triggered, this, [this, target]() {
                emit nodeAddRequested(target);
            }))
            menu.exec(event->globalPos());
        return;
    }
    QAction *add = menu.addAction(QStringLiteral("添加子节点"));
    QAction *ren = menu.addAction(QStringLiteral("重命名"));
    QAction *del = menu.addAction(QStringLiteral("删除"));
    const QString path = node->m_nodePath;
    const QString title = node->m_title;
    connect(add, &QAction::triggered, this, [this, path]() { emit nodeAddRequested(path); });
    connect(ren, &QAction::triggered, this,
            [this, path, title]() { emit nodeRenameRequested(path, title); });
    connect(del, &QAction::triggered, this, [this, path]() { emit nodeDeleteRequested(path); });
    menu.exec(event->globalPos());
}

// 分支折叠/展开：改折叠集合 → 重铺树 → 保持当前缩放并把被切换的分支带回视野。
// 折叠状态是本次查看内的临时状态（重开视频/切换导图即复位全展开）。
void MindMapView::handleBranchToggle(const QString &path)
{
    if (path.isEmpty() || path == QStringLiteral("0"))
        return; // 根不可折叠
    if (m_collapsed.contains(path))
        m_collapsed.remove(path);
    else
        m_collapsed.insert(path);
    rebuildTree();
    applyFilter();
    const QString toggled = path;
    for (QGraphicsItem *it : scene()->items()) {
        auto *node = dynamic_cast<MapNodeItem *>(it);
        if (node && node->m_nodePath == toggled) {
            centerOn(node);
            break;
        }
    }
}

// 按折叠状态重铺导图：折叠分支不展开子树（layoutTree 拿到的就是可见子树的 flat），
// 场景整体重建（≤80 节点，成本可忽略）。不改缩放/滚动——探索时保持视野。
void MindMapView::rebuildTree()
{
    scene()->clear();
    if (m_root.title.isEmpty() && m_root.children.isEmpty())
        return; // 空树：clearMindMap 已铺提示，这里防御

    const bool expandAll = !m_filter.trimmed().isEmpty(); // 搜索过滤中临时全展开
    QVector<MindMap::FlatNode> flat;
    QVector<NodeMeta> meta;
    collectVisible(m_root, -1, QStringLiteral("0"), expandAll, &flat, &meta);

    MindMap::LayoutParams lp;
    const QVector<MindMap::Vec2> pos = MindMap::layoutTree(flat, lp);

    // 连线先画（垫底）：父节点中心 → 子节点中心，三次贝塞尔横向出边
    QPen edgePen(edgeColor(), 1.4);
    for (int i = 1; i < flat.size(); ++i) {
        const int par = flat.at(i).parent;
        if (par < 0 || par >= pos.size())
            continue;
        const QPointF p1(pos.at(par).x, pos.at(par).y);
        const QPointF p2(pos.at(i).x, pos.at(i).y);
        QPainterPath edge(p1);
        const qreal mx = (p1.x() + p2.x()) / 2;
        edge.cubicTo(mx, p1.y(), mx, p2.y(), p2.x(), p2.y());
        scene()->addPath(edge, edgePen);
    }

    // 节点
    for (int i = 0; i < flat.size(); ++i) {
        const MindMap::FlatNode &f = flat.at(i);
        const MindMap::Vec2 &v = pos.at(i);
        const NodeMeta &m = meta.at(i);
        // 有孩子 = 分支（手动模块也要能折叠）；无孩子的叶子带时间/来源色点，其余为空分支
        MapNodeItem::Kind kind = f.parent < 0 ? MapNodeItem::Root
                                 : (m.hasChildren ? MapNodeItem::Branch
                                    : ((f.startMs >= 0 || f.source != MindMap::None)
                                           ? MapNodeItem::Leaf
                                           : MapNodeItem::Branch));
        QString tip = f.title;
        if (!f.note.isEmpty())
            tip += QStringLiteral("\n") + f.note;
        if (f.source == MindMap::Manual)
            tip += QStringLiteral("\n（手动添加；重新生成导图会保留）");
        if (f.startMs >= 0)
            tip += QStringLiteral("\n[%1] 点击跳转").arg(MediaUtils::formatHms(f.startMs));
        const bool collapsible = kind == MapNodeItem::Branch && m.hasChildren;
        if (collapsible) {
            tip += QStringLiteral("\n右键可添加子节点/重命名/删除；点击%1子树（%2 个下级节点）")
                       .arg(m_collapsed.contains(m.path) ? QStringLiteral("展开")
                                                         : QStringLiteral("折叠"))
                       .arg(m.hidden);
        }
        auto *item = new MapNodeItem(this, kind, f.title,
                                     f.startMs >= 0 ? MediaUtils::formatHms(f.startMs)
                                                    : QString(),
                                     f.startMs >= 0 || f.source != MindMap::None
                                         ? sourceColor(f.source)
                                         : QColor(),
                                     QPointF(v.x, v.y), tip);
        item->m_startMs = f.startMs;
        item->m_nodePath = m.path;
        item->m_hasKids = collapsible;
        item->m_hidden = m.hidden;
        item->m_collapsed = m_collapsed.contains(m.path);
        if (item->m_hasKids && f.parent >= 0) {
            // 折叠柄画在子树那一侧（按布局坐标相对父节点判向）
            const qreal px = pos.at(f.parent).x;
            item->m_childSide = v.x > px + 1 ? 1 : (v.x < px - 1 ? -1 : 1);
        }
        scene()->addItem(item);
    }
}

// 先序收集可见子树为 flat 列表（折叠分支则其子树不入列），meta 与 flat 严格对齐。
// 路径 "0.i.j…" 是子树下标路径——重排/展开后不变，作折叠状态键。
void MindMapView::collectVisible(const MindMap::Node &n, int parent, const QString &path,
                                 bool expandAll, QVector<MindMap::FlatNode> *flat,
                                 QVector<NodeMeta> *meta)
{
    MindMap::FlatNode f;
    f.title = n.title;
    f.note = n.note;
    f.startMs = n.startMs;
    f.source = n.source;
    f.parent = parent;
    f.depth = parent < 0 ? 0 : flat->at(parent).depth + 1;
    const int idx = flat->size();
    flat->append(f);

    NodeMeta m;
    m.path = path;
    m.hasChildren = !n.children.isEmpty();
    m.hidden = m.hasChildren ? MindMap::nodeCount(n) - 1 : 0; // 后代数（折叠标注用）
    meta->append(m);

    if (!expandAll && m_collapsed.contains(path))
        return; // 折叠中：子树不进可见集合
    for (int i = 0; i < n.children.size(); ++i)
        collectVisible(n.children.at(i), idx, path + QLatin1Char('.') + QString::number(i),
                       expandAll, flat, meta);
}

void MindMapView::wheelEvent(QWheelEvent *event)
{
    const double factor = event->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
    scale(factor, factor);
    event->accept();
}

void MindMapView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (!itemAt(event->pos()))
        fitToFit(); // 双击空白：适应窗口
    QGraphicsView::mouseDoubleClickEvent(event);
}

void MindMapView::resizeEvent(QResizeEvent *event)
{
    QGraphicsView::resizeEvent(event);
    // 首次拿到真实尺寸时适应一次（构造期铺的数据可能因视口 0 尺寸没适应成）
    if (!m_firstFitDone)
        fitToFit();
}
