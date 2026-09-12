// ===== 批量任务 UI：底部「任务队列」面板，负责组队/启停/删除/状态/说明。
#ifndef TASKPANELS_H
#define TASKPANELS_H

#include <QWidget>

#include "tasktypes.h"

class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
class QTimer;
class TaskManager;

// 底部「任务队列」：选择操作并加入课程/当前视频，管理并执行队列
//（移除/清空已完成/开始/取消在任务行的右键菜单里）
class TaskQueuePanel : public QWidget
{
    Q_OBJECT
public:
    explicit TaskQueuePanel(TaskManager *manager, QWidget *parent = nullptr);

signals:
    void addSelectedRequested(TaskOp op); // 需要主窗口读取课程列表所选
    void addCurrentRequested(TaskOp op);  // 加入当前播放视频

protected:
    bool eventFilter(QObject *obj, QEvent *event) override; // 监听表格尺寸变化以重排列宽

private:
    void reload();
    void updateHint();
    void layoutColumns();   // 5列：文件占2份、其余4列各占1份
    void refreshCellWrap(); // 除编号外各列文字按列宽自动折行，行高按最多行撑开

    TaskManager *m_mgr = nullptr;
    QComboBox *m_opCombo = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_hint = nullptr;
    QTimer *m_relayoutTimer = nullptr; // 尺寸变化后收尾重排，保证列宽/换行实时铺满
};

#endif // TASKPANELS_H
