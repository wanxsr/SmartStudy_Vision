// ===== 知识地图页（思维导图）：搜索过滤 + 补全提取 + 视频下拉 + 生成导图 + 放大。
//        数据自 MindMapStore 读（材料指纹比对提示过时），本类只做编排与渲染容器。
//        现只作为「导图」弹窗宿主（知识文档页按钮弹出；原知识中心页签已移除）。
//        （原术语网视图已随功能下线整体移除，2026-10-07）
#ifndef KNOWLEDGEMAPWIDGET_H
#define KNOWLEDGEMAPWIDGET_H

#include <QStringList>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class MindMapView;
class QPushButton;

class KnowledgeMapWidget : public QWidget
{
    Q_OBJECT
public:
    explicit KnowledgeMapWidget(QWidget *parent = nullptr);

    // 导图视图的可选视频（课程列表路径；展示文件名）
    void setVideoPaths(const QStringList &paths);
    // 跟随当前播放视频（导图视图的默认选中项）
    void setCurrentVideo(const QString &path);
    // 弹窗内嵌时隐藏「放大」按钮（避免弹窗套弹窗）
    void setEmbedMode(bool embed);

signals:
    // 用户点击某条叶子 → 跳到该视频该时间点
    void jumpRequested(const QString &path, qint64 startMs);
    // 用户点「补全提取」→ 主窗口扫描并入队「抽取知识点」
    void backfillRequested();
    // 用户点「生成导图」→ 携带视图下拉里选中的视频（空=主窗口回退当前播放视频）；
    // 用户看的是哪个视频的空态提示，生成的就应该是哪个视频
    void generateMindMapRequested(const QString &path);
    // 用户点「放大」→ 主窗口弹出大窗知识地图
    void zoomRequested();

private slots:
    void refreshMindMap(); // 读 MindMapStore 当前选中视频 → 铺导图
    // 手动编辑（视图右键 → 对话框 → 读改写 store；changed 信号自动刷新视图）
    void addNodeUnder(const QString &parentPath);              // 加子节点（标题可带时间前缀）
    void renameNodeAt(const QString &nodePath, const QString &oldTitle);
    void deleteNodeAt(const QString &nodePath);

private:
    QString selectedVideoPath() const;   // 导图当前选中视频（空=无）
    QString currentMaterialHash() const; // 选中视频的材料指纹（比对库内 src_hash 判过时）

    QComboBox *m_videoCombo = nullptr; // 选择看哪个视频的导图
    QLineEdit *m_search = nullptr;
    QPushButton *m_backfillBtn = nullptr;
    QPushButton *m_generateBtn = nullptr;
    QPushButton *m_zoomBtn = nullptr;
    QLabel *m_stats = nullptr;
    MindMapView *m_mapView = nullptr;
    QString m_currentVideo;
    QString m_filter;
    bool m_embed = false;
};

#endif // KNOWLEDGEMAPWIDGET_H
