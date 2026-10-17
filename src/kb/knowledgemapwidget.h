// ===== 知识地图弹窗（思维导图）：纯查看视图 + 右键手动编辑。
//        跟随当前播放视频，生成入口在 AI 助手对话（「生成思维导图」）——
//        面板不放操作控件（与总览页同一口径，2026-10-18 用户定案拆除顶部控件行：
//        搜索/补全提取/视频下拉/生成导图 均已移除）。
//        数据自 MindMapStore 读（材料指纹比对提示过时）。
//        （原术语网视图已随功能下线整体移除，2026-10-07）
#ifndef KNOWLEDGEMAPWIDGET_H
#define KNOWLEDGEMAPWIDGET_H

#include <QString>
#include <QWidget>

class QLabel;
class MindMapView;

class KnowledgeMapWidget : public QWidget
{
    Q_OBJECT
public:
    explicit KnowledgeMapWidget(QWidget *parent = nullptr);

    // 跟随当前播放视频（mediaLoaded / 打开导图窗时由主窗口驱动）
    void setCurrentVideo(const QString &path);

signals:
    // 用户点击某条叶子 → 跳到该视频该时间点
    void jumpRequested(const QString &path, qint64 startMs);

private slots:
    void refreshMindMap(); // 读 MindMapStore 当前视频 → 铺导图
    // 手动编辑（视图右键 → 对话框 → 读改写 store；changed 信号自动刷新视图）
    void addNodeUnder(const QString &parentPath);              // 加子节点（标题可带时间前缀）
    void renameNodeAt(const QString &nodePath, const QString &oldTitle);
    void deleteNodeAt(const QString &nodePath);

private:
    QString currentVideoPath() const;    // 当前展示的视频（空=无）
    QString currentMaterialHash() const; // 当前视频的材料指纹（比对库内 src_hash 判过时）

    QLabel *m_stats = nullptr;
    MindMapView *m_mapView = nullptr;
    QString m_currentVideo;
};

#endif // KNOWLEDGEMAPWIDGET_H
