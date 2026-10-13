// ===== 知识点管理面板（知识中心「知识点」页）：当前视频知识点条目的增删改 =====
//        数据源 KnowledgeStore（单条 API：addPoint/updatePoint/removePoint），
//        术语网/导图的聚合展示在主窗口 collectKnowledgeTerms —— store 的 changed
//        信号已驱动其刷新，本面板自己也在 changed 时重读列表。
//        新增/编辑走就地表单对话框（enterEditMode 同款交互习惯），删除直接生效。
#ifndef KNOWLEDGEPOINTSPANEL_H
#define KNOWLEDGEPOINTSPANEL_H

#include "knowledgestore.h"

#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

class KnowledgePointsPanel : public QWidget
{
    Q_OBJECT
public:
    explicit KnowledgePointsPanel(QWidget *parent = nullptr);

    QString videoPath() const { return m_path; }
    // 绑定视频（切换视频时调用，与总览/卡片同节奏）；durationMs 暂不使用（保持同签名）
    void setVideo(const QString &path, qint64 durationMs);

signals:
    // 跳到某条知识点的出处时间（面板只显示当前播放视频的知识点，主窗口直接 seek）
    void seekRequested(qint64 startMs);

private:
    void buildUi();
    void rebuild();
    // 表单编辑一条知识点（isNew=true 时展示"新增"标题）；确定回填 p 并返回 true
    bool editPoint(KnowledgePoint &p, bool isNew);

    QLabel *m_title = nullptr;
    QPushButton *m_addBtn = nullptr;
    QLineEdit *m_filterEdit = nullptr; // 过滤框（匹配术语/别名/片段）
    QLabel *m_hint = nullptr;
    QTableWidget *m_table = nullptr;
    QString m_path;
    QVector<KnowledgePoint> m_points; // 当前视频全部知识点（rebuild 时重读）
    QVector<KnowledgePoint> m_shown;  // 过滤后的显示集合（表格行/右键/双击定位用它）
};

#endif // KNOWLEDGEPOINTSPANEL_H
