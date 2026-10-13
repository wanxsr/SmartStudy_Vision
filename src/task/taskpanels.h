// ===== 批量任务 UI：右侧「任务」面板，只展示任务信息（编号/文件/操作/状态/说明）。
//        加队入口在课程列表右键与各功能按钮；取消/清空已完成/开始执行在任务行右键菜单。
#ifndef TASKPANELS_H
#define TASKPANELS_H

#include <QWidget>

#include "tasktypes.h"

class QTableWidgetItem;
class QTableWidget;
class QTimer;
class TaskManager;

// 「任务」面板：任务信息的只读表格视图（拖拽可调排队优先级）
class TaskQueuePanel : public QWidget
{
    Q_OBJECT
public:
    explicit TaskQueuePanel(TaskManager *manager, QWidget *parent = nullptr);

protected:
    bool eventFilter(QObject *obj, QEvent *event) override; // 监听表格尺寸变化以重排列宽

private:
    void reload();
    void layoutColumns();   // 5列：文件占2份、其余4列各占1份
    void refreshCellWrap(); // 除编号外各列文字按列宽自动折行，行高按最多行撑开
    // 增量刷新：行身份=任务 id，id 未变的行就地更新（进度心跳不再整表重建）
    QList<QTableWidgetItem *> makeRowItems(const TaskItem &t, int row);
    void updateRow(int row, const TaskItem &t);

    TaskManager *m_mgr = nullptr;
    QTableWidget *m_table = nullptr;
    QTimer *m_relayoutTimer = nullptr; // 尺寸变化后收尾重排，保证列宽/换行实时铺满
};

#endif // TASKPANELS_H
