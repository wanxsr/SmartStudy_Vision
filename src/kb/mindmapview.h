// ===== AI 思维导图画布：QGraphicsView 手绘节点与贝塞尔连线（项目首个 GraphicsView 用例）。
//        单视频 AI 层级导图（根居中左右分布，叶子点击跳视频时间戳，分支可折叠）。
//        数据/坐标全部由纯层（mindmap.{h,cpp}）算好，本类只负责渲染与交互。
//        （原术语网 GraphMode 已随功能下线整体移除，2026-10-07）
#ifndef MINDMAPVIEW_H
#define MINDMAPVIEW_H

#include <QGraphicsView>
#include <QSet>
#include <QString>
#include <QVector>

#include "mindmap.h"

class MapNodeItem;

class MindMapView : public QGraphicsView
{
    Q_OBJECT
public:
    explicit MindMapView(QWidget *parent = nullptr);

    // 铺单视频思维导图（path 为叶子跳转目标；root 须非空）
    void showMindMap(const QString &path, const QString &videoName, const MindMap::Node &root);
    void clearMindMap(const QString &hint); // 空态提示（未生成/无数据）
    // 搜索过滤：临时全展开（命中节点才可见），标题不含关键词的节点半透明
    void setFilter(const QString &text);
    void fitToFit(); // 适应窗口（铺完数据/双击空白共用）

signals:
    // 点击带时间戳的叶子 → 跳转该视频该时刻
    void leafClicked(const QString &path, qint64 startMs);
    // 右键菜单：添加子节点（parentPath 为树路径，"0"=根/空白处）/ 重命名 / 删除
    // （store 写回由宿主 KnowledgeMapWidget 完成，视图只发请求）
    void nodeAddRequested(const QString &parentPath);
    void nodeRenameRequested(const QString &nodePath, const QString &oldTitle);
    void nodeDeleteRequested(const QString &nodePath);

protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    friend class MapNodeItem; // 节点项回调视图信号
    // 节点铺场景元数据（与自建 flat 列表对齐）
    struct NodeMeta
    {
        QString path;        // 子树下标路径（"0.2.1"，折叠状态键；跨重排稳定）
        int hidden = 0;      // 折叠后将隐藏的后代数（展开时为子孙总数，提示文案用）
        bool hasChildren = false;
    };
    void handleLeafClick(qint64 startMs);
    void handleBranchToggle(const QString &path); // 分支折叠/展开（重铺树并保持缩放）
    void applyFilter(); // 按 m_filter 调各节点项透明度
    void rebuildTree(); // 按 m_root + m_collapsed 重铺导图（过滤中临时全展开）
    // 先序收集可见子树为 flat 列表（折叠分支不展开子树），meta 与 flat 对齐
    void collectVisible(const MindMap::Node &n, int parent, const QString &path, bool expandAll,
                        QVector<MindMap::FlatNode> *flat, QVector<NodeMeta> *meta);

    QString m_path;     // 当前导图视频路径
    QString m_videoName;
    QString m_filter;
    MindMap::Node m_root;      // 当前导图根（折叠/展开重排要用原树）
    QSet<QString> m_collapsed; // 折叠中的分支路径（本次查看内有效，不持久化）
    bool m_firstFitDone = false;
};

#endif // MINDMAPVIEW_H
