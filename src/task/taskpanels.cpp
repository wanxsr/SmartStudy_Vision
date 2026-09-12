#include "taskpanels.h"

#include "taskmanager.h"

#include <QColor>
#include <QComboBox>
#include <QDropEvent>
#include <algorithm>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QTableWidget>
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

TaskQueuePanel::TaskQueuePanel(TaskManager *manager, QWidget *parent)
    : QWidget(parent)
    , m_mgr(manager)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    // 操作类型 + 提示 + 加队入口（提示文字在中间自动伸缩，按钮与下拉框同宽风格）
    auto *row1 = new QHBoxLayout;
    m_opCombo = new QComboBox(this);
    m_opCombo->addItems({QStringLiteral("识别字幕"), QStringLiteral("检测断点(段落)"),
                         QStringLiteral("分析静音")});
    m_opCombo->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed); // 不再整行拉伸
    m_opCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_opCombo->setMaximumWidth(150);
    auto *btnAddSel = new QPushButton(QStringLiteral("+所选课程"), this);
    btnAddSel->setToolTip(QStringLiteral("把课程列表中已选中的视频加入队列（正在播放的视频除外）"));
    btnAddSel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed); // 与下拉框一致：按内容宽
    auto *btnAddCur = new QPushButton(QStringLiteral("+当前视频"), this);
    btnAddCur->setToolTip(QStringLiteral("对当前播放的视频直接执行：生成字幕=实时识别，不进任务队列"));
    btnAddCur->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_hint = new QLabel(this);
    m_hint->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
    row1->addWidget(m_opCombo);
    row1->addWidget(m_hint, 1); // 提示占据中间剩余空间
    row1->addWidget(btnAddSel);
    row1->addWidget(btnAddCur);
    lay->addLayout(row1);

    // 任务表：编号 / 文件 / 操作 / 状态 / 说明
    m_table = new QTableWidget(0, 5, this);
    m_table->setHorizontalHeaderLabels({QStringLiteral("编号"), QStringLiteral("文件"),
                                        QStringLiteral("操作"), QStringLiteral("状态"),
                                        QStringLiteral("说明")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setAlternatingRowColors(true);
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

    // 任务表右键菜单：移除/清空已完成/开始/取消（原底部控制行已并入）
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
                    if (t.state == TaskState::ok() || t.state == TaskState::fail()
                        || t.state == TaskState::cancelled()) {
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

    // 加队入口
    connect(btnAddSel, &QPushButton::clicked, this, [this]() {
        emit addSelectedRequested(static_cast<TaskOp>(m_opCombo->currentIndex()));
    });
    connect(btnAddCur, &QPushButton::clicked, this, [this]() {
        emit addCurrentRequested(static_cast<TaskOp>(m_opCombo->currentIndex()));
    });

    // 队列状态变化 -> 重载表格
    connect(m_mgr, &TaskManager::tasksChanged, this, [this]() { reload(); });
    connect(m_mgr, &TaskManager::taskChanged, this, [this](int) { reload(); });
    connect(m_mgr, &TaskManager::runningChanged, this,
            [this](bool) { updateHint(); reload(); });
    connect(m_mgr, &TaskManager::queueFinished, this, [this](bool) { updateHint(); reload(); });

    reload();
}

void TaskQueuePanel::reload()
{
    const QList<TaskItem> &items = m_mgr->tasks();
    m_table->setRowCount(items.size());
    for (int i = 0; i < items.size(); ++i) {
        const TaskItem &t = items.at(i);
        // 编号显示队列中的位次(移除后自动重排 1..N)；真实 id 存在 UserRole 供移除
        auto *id = new QTableWidgetItem(QString::number(i + 1));
        id->setData(Qt::UserRole, t.id);
        id->setTextAlignment(Qt::AlignCenter);
        auto *file = new QTableWidgetItem(QFileInfo(t.path).fileName());
        file->setToolTip(t.path);
        file->setData(Qt::UserRole + 1, file->text()); // 原始文件名，供按宽换行
        auto *op = new QTableWidgetItem(t.live ? QStringLiteral("实时字幕")
                                               : taskOpName(t.op));
        op->setData(Qt::UserRole + 1, op->text()); // 原始文本，供按列宽换行
        op->setTextAlignment(Qt::AlignCenter);
        auto *state = new QTableWidgetItem(t.state);
        state->setData(Qt::UserRole + 1, t.state);
        state->setTextAlignment(Qt::AlignCenter);
        if (t.state == TaskState::fail())
            state->setForeground(QColor(QStringLiteral("#EF5350")));
        else if (t.state == TaskState::ok())
            state->setForeground(QColor(QStringLiteral("#66BB6A")));
        else if (t.state == TaskState::cancelled())
            state->setForeground(QColor(QStringLiteral("#FFB74D")));
        auto *info = new QTableWidgetItem(t.info);
        info->setData(Qt::UserRole + 1, t.info);
        m_table->setItem(i, 0, id);
        m_table->setItem(i, 1, file);
        m_table->setItem(i, 2, op);
        m_table->setItem(i, 3, state);
        m_table->setItem(i, 4, info);
    }
    layoutColumns(); // 列宽与文件换行依赖布局，排在填表之后
    updateHint();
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

void TaskQueuePanel::updateHint()
{
    const bool running = m_mgr->isRunning();
    const bool anyQueued = m_mgr->totalCount() > 0;
    if (running)
        m_hint->setText(QStringLiteral("任务执行中…可随时取消"));
    else if (anyQueued)
        m_hint->setText(QStringLiteral("队列已就绪，右键任务行可开始执行"));
    else
        m_hint->setText(QStringLiteral("在右上课程列表多选视频，选择操作后加入队列"));
}
