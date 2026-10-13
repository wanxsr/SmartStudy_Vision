#include "taskpanels.h"

#include "taskmanager.h"
#include "theme.h"
#include "uihelpers.h"

#include <QColor>
#include <QDropEvent>
#include <QItemSelectionModel>
#include <algorithm>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHeaderView>
#include <QMenu>
#include <QScrollBar>
#include <QSet>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>

namespace {
// 按给定像素宽度把文本折成多行（尽量在字符处断行），供“文件”列换行显示用
QString wrapToWidth(const QString &text, int px, const QFontMetrics &fm)
{
    if (text.isEmpty() || px < 20)
        return text;
    if (fm.horizontalAdvance(text) <= px)
        return text;
    QString out;
    const int n = text.size();
    int i = 0;
    while (i < n) {
        int j = i;
        while (j < n && fm.horizontalAdvance(text.mid(i, j - i + 1)) <= px)
            ++j;
        if (j == i) // 单个字符都放不下：强制断行防死循环
            j = i + 1;
        out += text.mid(i, j - i);
        if (j < n)
            out += QLatin1Char('\n');
        i = j;
    }
    return out;
}
} // namespace

// ---------------- TaskQueuePanel ----------------
// 只展示任务信息本身：顶部控件行（操作下拉/+所选课程/+当前视频/提示）已删除，
// 加队入口在课程列表右键与各功能按钮；取消/清空已完成/开始执行在表格右键菜单。

TaskQueuePanel::TaskQueuePanel(TaskManager *manager, QWidget *parent)
    : QWidget(parent)
    , m_mgr(manager)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    // 任务表：编号 / 文件 / 操作 / 状态 / 说明
    m_table = new QTableWidget(0, 5, this);
    UiHelpers::setupTable(m_table, {QStringLiteral("编号"), QStringLiteral("文件"),
                                    QStringLiteral("操作"), QStringLiteral("状态"),
                                    QStringLiteral("说明")});
    m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); // 比例列铺满，不出现右侧空滚动区
    m_table->installEventFilter(this); // 尺寸变化时按比例重排列宽
    // 拖拽排序：拖动排队中的任务行到目标位置调整优先级（Drop 事件在 eventFilter 里接管）
    m_table->setDragEnabled(true);
    m_table->setAcceptDrops(true);
    m_table->viewport()->setAcceptDrops(true);
    m_table->setDragDropOverwriteMode(false);
    m_table->setDropIndicatorShown(true);
    m_table->setDragDropMode(QAbstractItemView::DragDrop);
    m_table->setDefaultDropAction(Qt::MoveAction);
    m_table->viewport()->installEventFilter(this);
    lay->addWidget(m_table, 1);

    // 尺寸连续变化后收尾再排一次，保证列宽/折行即时铺满、不残留右侧空白
    m_relayoutTimer = new QTimer(this);
    m_relayoutTimer->setSingleShot(true);
    connect(m_relayoutTimer, &QTimer::timeout, this, [this]() { layoutColumns(); });

    // 任务表右键菜单：取消所选/清空已完成/开始执行
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QTableWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
                QTableWidgetItem *item = m_table->itemAt(pos);
                if (item && m_table->selectionModel()->selectedRows().isEmpty())
                    m_table->selectRow(item->row()); // 点中未选的行先单选它
                const int selCount = m_table->selectionModel()->selectedRows().size();
                const bool running = m_mgr->isRunning();
                const bool anyQueued = m_mgr->totalCount() > 0;
                bool anyFinished = false;
                for (const TaskItem &t : m_mgr->tasks()) {
                    if (t.state == TaskState::Ok || t.state == TaskState::Failed
                        || t.state == TaskState::Cancelled) {
                        anyFinished = true;
                        break;
                    }
                }
                QMenu menu(this);
                QAction *cancelSelAct =
                    menu.addAction(QStringLiteral("取消所选任务（进行中的立即终止）"));
                cancelSelAct->setEnabled(selCount > 0);
                QAction *clearAct = menu.addAction(QStringLiteral("清空已完成"));
                clearAct->setEnabled(anyFinished);
                menu.addSeparator();
                QAction *startAct = menu.addAction(QStringLiteral("开始执行"));
                startAct->setEnabled(!running && anyQueued);
                const QAction *chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
                if (!chosen)
                    return;
                if (chosen == cancelSelAct) {
                    QList<int> ids;
                    const auto rows = m_table->selectionModel()->selectedRows();
                    for (const QModelIndex &ix : rows) {
                        if (QTableWidgetItem *it = m_table->item(ix.row(), 0))
                            ids << it->data(Qt::UserRole).toInt();
                    }
                    for (int id : ids)
                        m_mgr->cancelTask(id); // 排队=移除；正在执行=杀进度后继续队列
                } else if (chosen == clearAct) {
                    m_mgr->clearFinished();
                } else if (chosen == startAct) {
                    m_mgr->start();
                }
            });

    // 队列状态变化 -> 重载表格
    connect(m_mgr, &TaskManager::tasksChanged, this, [this]() { reload(); });
    connect(m_mgr, &TaskManager::taskChanged, this, [this](int) { reload(); });
    connect(m_mgr, &TaskManager::runningChanged, this, [this](bool) { reload(); });
    connect(m_mgr, &TaskManager::queueFinished, this, [this](bool) { reload(); });

    reload();
}

// 任务状态文字的语义色（统一取自 theme.h，与课程列表状态点同口径）；非终态恢复默认色
static void applyStateColor(QTableWidgetItem *stateItem, TaskState state)
{
    if (state == TaskState::Failed)
        stateItem->setForeground(Theme::colorDanger());
    else if (state == TaskState::Ok)
        stateItem->setForeground(Theme::colorSuccess());
    else if (state == TaskState::Cancelled)
        stateItem->setForeground(Theme::colorWarning());
    else
        stateItem->setData(Qt::ForegroundRole, QVariant()); // 清除覆盖，回到默认
}

void TaskQueuePanel::reload()
{
    const QList<TaskItem> &items = m_mgr->tasks();

    // 选区按任务 id 记录、刷新后恢复；滚动位置一并保留——
    // taskChanged 心跳（识别进行中约 400ms 一次）不该打断用户的选中与浏览
    QSet<int> selectedIds;
    for (const QModelIndex &ix : m_table->selectionModel()->selectedRows()) {
        if (auto *it = m_table->item(ix.row(), 0))
            selectedIds.insert(it->data(Qt::UserRole).toInt());
    }
    const int scrollY = m_table->verticalScrollBar()->value();

    const int newCount = items.size();
    const int oldCount = m_table->rowCount();
    m_table->setRowCount(newCount);
    for (int i = 0; i < newCount; ++i) {
        const TaskItem &t = items.at(i);
        QTableWidgetItem *idItem = (i < oldCount) ? m_table->item(i, 0) : nullptr;
        if (idItem && idItem->data(Qt::UserRole).toInt() == t.id) {
            updateRow(i, t); // 同一任务：就地刷新（状态/说明变了才写）
        } else {
            // 该行的任务变了（新增/移除/重排）：清旧格整体重建
            for (int c = 0; c < 5; ++c) {
                if (QTableWidgetItem *old = m_table->item(i, c))
                    delete m_table->takeItem(i, c);
            }
            const auto cells = makeRowItems(t, i);
            for (int c = 0; c < 5; ++c)
                m_table->setItem(i, c, cells.at(c));
        }
    }

    if (!selectedIds.isEmpty()) {
        // 逐行 Select|Rows 累加恢复多选（selectRow 是 ClearAndSelect 语义，
        // 循环调用会把多选塌缩成最后一行）；先清一次再累加
        QItemSelectionModel *sel = m_table->selectionModel();
        sel->clearSelection();
        for (int r = 0; r < newCount; ++r) {
            if (auto *it = m_table->item(r, 0)) {
                if (selectedIds.contains(it->data(Qt::UserRole).toInt()))
                    sel->select(m_table->model()->index(r, 0),
                                QItemSelectionModel::Select | QItemSelectionModel::Rows);
            }
        }
    }
    m_table->verticalScrollBar()->setValue(scrollY);

    layoutColumns(); // 列宽与文件换行依赖布局，排在填表之后
}

QList<QTableWidgetItem *> TaskQueuePanel::makeRowItems(const TaskItem &t, int row)
{
    // 编号显示队列中的位次(移除后自动重排 1..N)；真实 id 存在 UserRole 供移除/取消
    auto *id = new QTableWidgetItem(QString::number(row + 1));
    id->setData(Qt::UserRole, t.id);
    id->setTextAlignment(Qt::AlignCenter);
    auto *file = new QTableWidgetItem(QFileInfo(t.path).fileName());
    file->setToolTip(t.path);
    file->setData(Qt::UserRole + 1, file->text()); // 原始文件名，供按宽换行
    // 实时字幕行仍显示「实时字幕」；其他实时监视行（实时 AI 优化字幕等）按操作名显示
    auto *op = new QTableWidgetItem(
        (t.live && t.op == TaskOp::Subtitle) ? QStringLiteral("实时字幕") : taskOpName(t.op));
    op->setData(Qt::UserRole + 1, op->text()); // 原始文本，供按列宽换行
    op->setTextAlignment(Qt::AlignCenter);
    auto *state = new QTableWidgetItem(taskStateName(t.state));
    state->setData(Qt::UserRole + 1, state->text()); // 原始文本，供按列宽换行
    state->setData(Qt::UserRole + 2, int(t.state));  // 状态枚举，供变更比对
    state->setTextAlignment(Qt::AlignCenter);
    applyStateColor(state, t.state);
    auto *info = new QTableWidgetItem(t.info);
    info->setData(Qt::UserRole + 1, t.info);
    return {id, file, op, state, info};
}

void TaskQueuePanel::updateRow(int row, const TaskItem &t)
{
    if (auto *id = m_table->item(row, 0)) {
        const QString n = QString::number(row + 1);
        if (id->text() != n)
            id->setText(n); // 位次可能因上方移除而变；UserRole 的任务 id 未变无需重设
    }
    // 比对口径用 UserRole+1（未折行的原文）：折行文本由 refreshCellWrap 按列宽生成
    auto setFull = [this](int row, int col, const QString &full) {
        QTableWidgetItem *it = m_table->item(row, col);
        if (!it || it->data(Qt::UserRole + 1) == full)
            return;
        it->setData(Qt::UserRole + 1, full);
        it->setText(full);
    };
    setFull(row, 1, QFileInfo(t.path).fileName());
    setFull(row, 2, (t.live && t.op == TaskOp::Subtitle) ? QStringLiteral("实时字幕")
                                                         : taskOpName(t.op));
    setFull(row, 4, t.info);
    if (QTableWidgetItem *st = m_table->item(row, 3)) {
        if (st->data(Qt::UserRole + 2).toInt() != int(t.state)) {
            st->setData(Qt::UserRole + 2, int(t.state));
            const QString text = taskStateName(t.state);
            st->setData(Qt::UserRole + 1, text);
            st->setText(text);
            applyStateColor(st, t.state);
        }
    }
}

void TaskQueuePanel::layoutColumns()
{
    QHeaderView *hdr = m_table->horizontalHeader();
    if (!hdr)
        return;
    const int avail = m_table->viewport()->width();
    if (avail <= 20) // 尚未布局，等 Resize 事件再排
        return;
    // 5列：文件占2份，其余4列各占1份（共6份），全部禁拖拽拖
    const int unit = avail / 6;
    if (unit <= 0)
        return;
    hdr->setSectionResizeMode(QHeaderView::Fixed);
    hdr->resizeSection(0, unit);       // 编号
    hdr->resizeSection(1, unit * 2);   // 文件(双倍)
    hdr->resizeSection(2, unit);       // 操作
    hdr->resizeSection(3, unit);       // 状态
    hdr->resizeSection(4, unit);       // 说明
    refreshCellWrap();
}

void TaskQueuePanel::refreshCellWrap()
{
    const QFontMetrics fm(m_table->font());
    const int pad = 12; // 单元格左右内边距
    for (int r = 0; r < m_table->rowCount(); ++r) {
        int lines = 1;
        // 编号(列0)是短数字不折行；其余 1..4 列各自按列宽折行
        for (int c = 1; c <= 4; ++c) {
            QTableWidgetItem *it = m_table->item(r, c);
            if (!it)
                continue;
            const QString full = it->data(Qt::UserRole + 1).toString();
            if (full.isEmpty())
                continue;
            const int colW = m_table->columnWidth(c) - pad;
            QString wrapped = (colW > 20) ? wrapToWidth(full, colW, fm) : full;
            if (it->text() != wrapped)
                it->setText(wrapped);
            lines = qMax(lines, wrapped.count(QLatin1Char('\n')) + 1);
        }
        // 行高按本行最多折行数撑开，保证所有文字完整可见
        m_table->setRowHeight(r, qMax(22, lines * (fm.height() + 4) + 8));
    }
}

bool TaskQueuePanel::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_table && event->type() == QEvent::Resize) {
        layoutColumns();               // 即时重排
        if (m_relayoutTimer)
            m_relayoutTimer->start(50); // 布局落定后再收尾一次，避免残留空白
        return false;
    }
    // 视口拖放：接管 Drop，把选中任务移动到落点行，实现拖拽调优先级
    if (obj == m_table->viewport()) {
        if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
            event->accept();
            return true;
        }
        if (event->type() == QEvent::Drop) {
            auto *de = static_cast<QDropEvent *>(event);
            const QPoint pos = de->position().toPoint();
            QTableWidgetItem *item = m_table->itemAt(pos);
            int targetRow = m_table->rowCount(); // 空白处 → 移到末尾
            if (item) {
                targetRow = item->row();
                const QRect r = m_table->visualItemRect(item);
                if (pos.y() > r.center().y())
                    ++targetRow; // 落点在该行下半部 → 插到它之后
            }
            QList<int> ids;
            const auto rows = m_table->selectionModel()->selectedRows();
            QList<int> sortedRows;
            for (const QModelIndex &ix : rows)
                sortedRows << ix.row();
            std::sort(sortedRows.begin(), sortedRows.end());
            for (int r : sortedRows) {
                if (QTableWidgetItem *it = m_table->item(r, 0))
                    ids << it->data(Qt::UserRole).toInt();
            }
            if (!ids.isEmpty())
                m_mgr->moveTasks(ids, targetRow);
            return true; // 吞掉默认移动行为，由 TaskManager 统一重排
        }
    }
    return QWidget::eventFilter(obj, event);
}
