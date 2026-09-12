#include "clipwidgets.h"

#include "clipstore.h"
#include "logger.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

// ============================ 圆点图标 ============================
namespace {

QPixmap dotPixmap(const QColor &color)
{
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(color);
    p.setPen(Qt::NoPen);
    p.drawEllipse(1, 1, 10, 10);
    return pm;
}

} // namespace

// ============================ ClipListPanel ============================
ClipListPanel::ClipListPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);

    auto *title = new QLabel(QStringLiteral("当前视频的断点（双击跳转，右键管理）"), this);
    title->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
    lay->addWidget(title);

    m_list = new QListWidget(this);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    lay->addWidget(m_list, 1);

    connect(m_list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (!item)
            return;
        emit jumpRequested(item->data(Qt::UserRole).toLongLong());
    });
    connect(m_list, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QListWidgetItem *item = m_list->itemAt(pos);
        QMenu menu(this);
        QAction *jump = menu.addAction(QStringLiteral("跳到该断点"));
        QAction *del = menu.addAction(QStringLiteral("删除该断点"));
        menu.addSeparator();
        QAction *clear = menu.addAction(QStringLiteral("清空当前视频断点"));
        if (!item)
            jump->setEnabled(false);
        QAction *chosen = menu.exec(m_list->viewport()->mapToGlobal(pos));
        if (!chosen)
            return;
        if (chosen == jump && item)
            emit jumpRequested(item->data(Qt::UserRole).toLongLong());
        else if (chosen == del && item)
            emit deleteRequested(item->data(Qt::UserRole + 1).toInt());
        else if (chosen == clear)
            emit clearRequested();
    });

    connect(&ClipStore::instance(), &ClipStore::clipsChanged, this, [this](const QString &path) {
        if (path == m_path)
            reload();
    });
}

void ClipListPanel::setVideoPath(const QString &path)
{
    m_path = path;
    reload();
}

void ClipListPanel::reload()
{
    m_list->clear();
    if (m_path.isEmpty())
        return;
    const QVector<Clip> clips = ClipStore::instance().clips(m_path);
    for (int i = 0; i < clips.size(); ++i) {
        const Clip &c = clips.at(i);
        QString text = clipHms(c.start);
        if (c.isRange())
            text += QStringLiteral(" ~ ") + clipHms(c.end);
        text += QStringLiteral("   ") + c.label;
        auto *item = new QListWidgetItem(dotPixmap(c.typeColor()), text, m_list);
        item->setData(Qt::UserRole, static_cast<qlonglong>(c.start));
        item->setData(Qt::UserRole + 1, i);
        item->setToolTip(QStringLiteral("%1断点 · %2").arg(c.typeName(), c.label));
    }
    m_list->setCurrentRow(0);
}

// ============================ ClipManagerWidget ============================
ClipManagerWidget::ClipManagerWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    // 第一行：手动添加断点（在关键词输入框左边）+ 关键词检测
    auto *row1 = new QHBoxLayout;
    m_btnAdd = new QPushButton(QStringLiteral("＋ 在当前时刻添加断点"), this);
    m_btnAdd->setToolTip(QStringLiteral("把播放头当前位置记为一个手动断点"));
    row1->addWidget(m_btnAdd);
    row1->addWidget(new QLabel(QStringLiteral("关键词:"), this));
    m_keywordEdit = new QLineEdit(this);
    m_keywordEdit->setPlaceholderText(QStringLiteral("多个词用空格/逗号分隔，如：重点 公式 总结"));
    row1->addWidget(m_keywordEdit, 1);
    auto *btnDetect = new QPushButton(QStringLiteral("从字幕检测断点"), this);
    btnDetect->setToolTip(QStringLiteral("在当前视频字幕中找含关键词的句子作为断点；关键词留空=按段落空档自动切分"));
    row1->addWidget(btnDetect);
    m_btnAiLabel = new QPushButton(QStringLiteral("AI 打关键词"), this);
    m_btnAiLabel->setToolTip(QStringLiteral("用本地大模型为已有断点生成主题关键词标签（需先有字幕与本地模型）"));
    row1->addWidget(m_btnAiLabel);
    lay->addLayout(row1);

    // 表格（跳转/删除/清空已移到表格行的右键菜单）
    m_table = makeTable();
    lay->addWidget(m_table, 1);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QTableWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
                QTableWidgetItem *item = m_table->itemAt(pos);
                QMenu menu(this);
                QAction *jumpAct = menu.addAction(QStringLiteral("跳到该断点"));
                jumpAct->setEnabled(item != nullptr);
                QAction *delAct = menu.addAction(QStringLiteral("删除所选断点"));
                delAct->setEnabled(item != nullptr);
                menu.addSeparator();
                QAction *clearAct = menu.addAction(QStringLiteral("清空全部断点"));
                clearAct->setEnabled(!m_path.isEmpty() && m_table->rowCount() > 0);
                const QAction *chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
                if (!chosen)
                    return;
                if (chosen == jumpAct && item) {
                    emit jumpRequested(item->data(Qt::UserRole).toLongLong());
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

    connect(m_btnAdd, &QPushButton::clicked, this, [this]() { emit manualAddRequested(); });
    connect(btnDetect, &QPushButton::clicked, this,
            [this]() { emit keywordDetectRequested(m_keywordEdit->text()); });
    connect(m_keywordEdit, &QLineEdit::returnPressed, this,
            [this]() { emit keywordDetectRequested(m_keywordEdit->text()); });
    connect(m_btnAiLabel, &QPushButton::clicked, this, [this]() { emit aiLabelRequested(); });

    connect(&ClipStore::instance(), &ClipStore::clipsChanged, this, [this](const QString &path) {
        if (path == m_path)
            populate();
    });

    m_table->setEnabled(false);
    populate();
}

QTableWidget *ClipManagerWidget::makeTable()
{
    auto *table = new QTableWidget(0, 4, this);
    table->setObjectName(QStringLiteral("clipTable"));
    table->setHorizontalHeaderLabels({QStringLiteral("类型"), QStringLiteral("标签"),
                                      QStringLiteral("开始"), QStringLiteral("结束")});
    table->verticalHeader()->setVisible(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setAlternatingRowColors(true);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    connect(table, &QTableWidget::cellDoubleClicked, this,
            &ClipManagerWidget::onCellDoubleClicked);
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
    m_table->setRowCount(0);
    if (m_path.isEmpty()) {
        refreshEnabled();
        return;
    }
    const QVector<Clip> clips = ClipStore::instance().clips(m_path);
    m_table->setRowCount(clips.size());
    for (int i = 0; i < clips.size(); ++i) {
        const Clip &c = clips.at(i);
        auto *typeItem = new QTableWidgetItem(c.typeName());
        typeItem->setForeground(c.typeColor());
        typeItem->setTextAlignment(Qt::AlignCenter);
        auto *labelItem = new QTableWidgetItem(c.label);
        auto *startItem = new QTableWidgetItem(clipHms(c.start));
        startItem->setData(Qt::UserRole, static_cast<qlonglong>(c.start));
        auto *endItem = new QTableWidgetItem(c.isRange() ? clipHms(c.end) : QStringLiteral("—"));
        endItem->setData(Qt::UserRole, static_cast<qlonglong>(c.end));
        m_table->setItem(i, 0, typeItem);
        m_table->setItem(i, 1, labelItem);
        m_table->setItem(i, 2, startItem);
        m_table->setItem(i, 3, endItem);
    }
    m_table->setCurrentCell(0, 0);
    refreshEnabled();
}

void ClipManagerWidget::refreshEnabled()
{
    const bool hasVideo = !m_path.isEmpty();
    m_btnAdd->setEnabled(hasVideo);
    m_btnAiLabel->setEnabled(hasVideo);
    m_table->setEnabled(hasVideo);
}

void ClipManagerWidget::onCellDoubleClicked(int row, int col)
{
    Q_UNUSED(col);
    QTableWidgetItem *it = m_table->item(row, 2);
    if (it)
        emit jumpRequested(it->data(Qt::UserRole).toLongLong());
}
