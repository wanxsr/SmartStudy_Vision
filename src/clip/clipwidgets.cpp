#include "clipwidgets.h"

#include "clipstore.h"
#include "settingsdialog.h" // AppSettings::clipMarkerColor（手动断点展示色）
#include "uihelpers.h"
#include "logger.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QToolButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

// ============================ ClipManagerWidget ============================
ClipManagerWidget::ClipManagerWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    // 控件行压到最矮：断点面板以表格为主，顶部一行只留必要入口
    lay->setContentsMargins(4, 4, 4, 4);
    lay->setSpacing(4);

    // 单行控件：关键词/关注点输入 + 任务下拉（检测断点的入口已收敛：手动添加=工具栏，
    // 检测/AI 任务=下拉选项）
    auto *row1 = new QHBoxLayout;
    row1->setSpacing(4);
    const int compactH = 22; // 比默认按钮矮一截，把空间留给表格
    m_keywordEdit = new QLineEdit(this);
    m_keywordEdit->setPlaceholderText(QStringLiteral("关键词/关注点（空格分隔，留空=段落切分）"));
    m_keywordEdit->setFixedHeight(compactH);
    row1->addWidget(m_keywordEdit, 1);

    // 任务下拉：检测类任务统一收进菜单（面板只留一个入口，界面更干净）
    auto *taskBtn = new QToolButton(this);
    taskBtn->setText(QStringLiteral("检测任务"));
    taskBtn->setPopupMode(QToolButton::InstantPopup);
    taskBtn->setFixedHeight(compactH);
    taskBtn->setToolTip(QStringLiteral(
        "「关键词/段落检测」：在字幕里找含关键词的句子打标签（同一话题连续提及只记一次），"
        "输入框留空=按段落空档自动切分；"
        "「AI 自动标签」：云端大模型自动找关键位置并起名（需在线 API Key），"
        "输入框内容作为关注点。重跑会替换上一次检测结果，手动标签保留"));
    auto *taskMenu = new QMenu(taskBtn);
    taskMenu->addAction(QStringLiteral("关键词/段落检测"), this,
                        [this]() { emit keywordDetectRequested(m_keywordEdit->text()); });
    taskMenu->addAction(QStringLiteral("AI 自动标签"), this,
                        [this]() { emit aiClipRequested(m_keywordEdit->text()); });
    taskBtn->setMenu(taskMenu);
    row1->addWidget(taskBtn);
    lay->addLayout(row1);

    // 表格（跳转/删除/清空已移到表格行的右键菜单）
    m_table = makeTable();
    lay->addWidget(m_table, 1);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QTableWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
                QTableWidgetItem *item = m_table->itemAt(pos);
                QMenu menu(this);
                QAction *jumpAct = menu.addAction(QStringLiteral("跳到该标签"));
                jumpAct->setEnabled(item != nullptr);
                QAction *renameAct = menu.addAction(QStringLiteral("重命名该标签（或双击标签列）"));
                renameAct->setEnabled(item != nullptr);
                QAction *delAct = menu.addAction(QStringLiteral("删除所选标签"));
                delAct->setEnabled(item != nullptr);
                menu.addSeparator();
                QAction *clearAct = menu.addAction(QStringLiteral("清空全部标签"));
                clearAct->setEnabled(!m_path.isEmpty() && m_table->rowCount() > 0);
                const QAction *chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
                if (!chosen)
                    return;
                if (chosen == jumpAct && item) {
                    // 跳转时间存在「位置」列(0)的 UserRole；点中其他列时取同行位置列
                    QTableWidgetItem *posIt = m_table->item(item->row(), 0);
                    emit jumpRequested(posIt ? posIt->data(Qt::UserRole).toLongLong() : 0);
                } else if (chosen == renameAct && item) {
                    renameClipAt(item->row());
                } else if (chosen == delAct) {
                    if (m_path.isEmpty())
                        return;
                    if (item) {
                        // 点中的行保证在选中集合里（未选时先单选它）
                        if (m_table->selectedItems().isEmpty())
                            m_table->selectRow(item->row());
                    }
                    QList<int> rows;
                    const QList<QTableWidgetItem *> sel = m_table->selectedItems();
                    for (QTableWidgetItem *it : sel) {
                        if (!rows.contains(it->row()))
                            rows << it->row();
                    }
                    std::sort(rows.begin(), rows.end(), std::greater<int>());
                    for (int r : rows)
                        ClipStore::instance().removeClipAt(m_path, r);
                    Logger::instance().info(
                        QStringLiteral("断点管理：删除 %1 个断点").arg(rows.size()));
                } else if (chosen == clearAct) {
                    if (m_path.isEmpty())
                        return;
                    ClipStore::instance().clearClips(m_path);
                    Logger::instance().info(
                        QStringLiteral("断点管理：已清空 %1 的断点").arg(m_path));
                }
            });

    connect(&ClipStore::instance(), &ClipStore::clipsChanged, this,
            [this](const QString &path) {
                // m_selfUpdate 期间是本类自己在写库（就地改名），不重建表格——
                // 否则 populate 会全量重铺并把选区打回第 0 行
                if (path == m_path && !m_selfUpdate)
                    populate();
            });

    m_table->setEnabled(false);
    populate();
}

QTableWidget *ClipManagerWidget::makeTable()
{
    // 只显示三列：位置（跳转用）/ 类型 / 标签（为什么记这个断点；双击可就地改名）
    auto *table = new QTableWidget(0, 3, this);
    table->setObjectName(QStringLiteral("clipTable"));
    UiHelpers::setupTable(table, {QStringLiteral("位置"), QStringLiteral("类型"),
                                  QStringLiteral("标签")});
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    connect(table, &QTableWidget::cellDoubleClicked, this,
            &ClipManagerWidget::onCellDoubleClicked);
    // 标签就地编辑写回（populate 期间 m_selfUpdate 守卫防反馈回路）
    connect(table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (m_selfUpdate || item->column() != 2 || m_path.isEmpty())
            return;
        const int row = item->row();
        QVector<Clip> list = ClipStore::instance().clips(m_path);
        if (row < 0 || row >= list.size())
            return;
        QString label = item->text().trimmed();
        if (label.isEmpty())
            label = QStringLiteral("无"); // 用户清空 → 回落默认
        if (label == list.at(row).label)
            return;
        list[row].label = label;
        m_selfUpdate = true;
        ClipStore::instance().setClips(m_path, list); // clipsChanged → populate（被守卫跳过）→ 此处自行还原
        m_table->item(row, 2)->setText(label);        // 显示规范化后的文本（如回落"无"）
        m_selfUpdate = false;
        Logger::instance().info(QStringLiteral("断点管理：标签就地修改 @ %1 → %2")
                                    .arg(clipHms(list.at(row).start), label));
    });
    return table;
}

void ClipManagerWidget::setVideoPath(const QString &path)
{
    m_path = path;
    m_table->setEnabled(!path.isEmpty());
    if (!path.isEmpty() && !m_selfUpdate)
        populate();
    refreshEnabled();
}

void ClipManagerWidget::populate()
{
    m_selfUpdate = true; // 行构建期间的 itemChanged 是程序写入，不是用户编辑
    m_table->setRowCount(0);
    if (m_path.isEmpty()) {
        m_selfUpdate = false;
        refreshEnabled();
        return;
    }
    const QVector<Clip> clips = ClipStore::instance().clips(m_path);
    m_table->setRowCount(clips.size());
    for (int i = 0; i < clips.size(); ++i) {
        const Clip &c = clips.at(i);
        // 位置（UserRole=开始毫秒，双击/右键跳转都取这）
        auto *posItem = new QTableWidgetItem(clipHms(c.start));
        posItem->setData(Qt::UserRole, static_cast<qlonglong>(c.start));
        posItem->setTextAlignment(Qt::AlignCenter);
        auto *typeItem = new QTableWidgetItem(c.typeName());
        typeItem->setForeground(clipDisplayColor(c, AppSettings::clipMarkerColor())); // 与进度条标记同色
        typeItem->setTextAlignment(Qt::AlignCenter);
        // 标签（为什么记这个断点）：AI/关键词检测自动命名；手动=添加时输入（默认"无"）；双击就地改
        auto *labelItem = new QTableWidgetItem(c.label);
        m_table->setItem(i, 0, posItem);
        m_table->setItem(i, 1, typeItem);
        m_table->setItem(i, 2, labelItem);
    }
    m_table->setCurrentCell(0, 0);
    m_selfUpdate = false;
    refreshEnabled();
}

void ClipManagerWidget::refreshEnabled()
{
    const bool hasVideo = !m_path.isEmpty();
    m_table->setEnabled(hasVideo);
}

void ClipManagerWidget::onCellDoubleClicked(int row, int col)
{
    if (col == 2) {
        // 双击标签 = 就地编辑（全局 NoEditTriggers 下显式开编辑器；其他列双击=跳转）
        if (QTableWidgetItem *it = m_table->item(row, 2))
            m_table->editItem(it);
        return;
    }
    QTableWidgetItem *it = m_table->item(row, 0);
    if (it)
        emit jumpRequested(it->data(Qt::UserRole).toLongLong());
}

void ClipManagerWidget::renameClipAt(int row)
{
    if (m_path.isEmpty() || row < 0 || row >= m_table->rowCount())
        return;
    QVector<Clip> list = ClipStore::instance().clips(m_path);
    if (row >= list.size())
        return;
    bool ok = false;
    const QString text = QInputDialog::getText(
        this, QStringLiteral("重命名标签"), QStringLiteral("标签："),
        QLineEdit::Normal, list.at(row).label, &ok);
    if (!ok || text.trimmed().isEmpty())
        return;
    list[row].label = text.trimmed();
    m_selfUpdate = true; // 就地更新单元格文本，不走 populate 全表重建（保住选区与滚动位置）
    ClipStore::instance().setClips(m_path, list);
    if (QTableWidgetItem *it = m_table->item(row, 2))
        it->setText(list.at(row).label);
    m_selfUpdate = false;
    Logger::instance().info(QStringLiteral("断点管理：重命名 %1 → %2")
                                .arg(clipHms(list.at(row).start), list.at(row).label));
}
