#include "subtitleeditorwidget.h"

#include "mediautils.h"
#include "subtitlestore.h"
#include "uihelpers.h"

#include <QAbstractItemView>
#include <QColor>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QTimer>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

namespace {
enum Column { ColIndex = 0, ColStart, ColEnd, ColText, ColTranslation, ColKeyword };
constexpr int kStartCol = ColStart;

// 显示/编辑用：只到 时:分:秒，不带毫秒（内部仍按毫秒存储，保证对齐精确）
inline QString hmsTime(qint64 ms)
{
    return MediaUtils::formatHms(ms); // 统一口径：与断点/静音/进度条时间显示一致
}

// 单元格文本统一从这里生成：增量刷新的比对与写入共用同一定义，避免两处口径漂移
QString cueCellText(const Subtitle::Cue &c, int col, int row)
{
    switch (col) {
    case ColIndex:
        return QString::number(row + 1);
    case ColStart:
        return hmsTime(c.start);
    case ColEnd:
        return hmsTime(c.end);
    case ColText:
        return c.text;
    case ColTranslation:
        return c.translation; // 译文（双语第二行；空=未翻译）
    case ColKeyword:
        return c.keywords.join(QStringLiteral("、"));
    }
    return QString();
}
}

SubtitleEditorWidget::SubtitleEditorWidget(QWidget *parent)
    : QWidget(parent)
{
    buildUi();

    connect(m_table, &QTableWidget::cellChanged, this, &SubtitleEditorWidget::onCellChanged);
    connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int row, int column) {
        // 只读表（断点/静音）是"双击整行跳转"；本表的时间/文本列双击要进入编辑，
        // 所以跳转只放在只读的序号列（右键菜单另提供增删行）
        if (column == ColIndex) {
            const QVector<Subtitle::Cue> cues = currentCues();
            if (row >= 0 && row < cues.size())
                emit seekRequested(cues.at(row).start);
        }
    });
    connect(m_polishBtn, &QPushButton::clicked, this, &SubtitleEditorWidget::polishRequested);
    connect(m_translateBtn, &QPushButton::clicked, this, &SubtitleEditorWidget::translateRequested);
    connect(m_importBtn, &QPushButton::clicked, this, &SubtitleEditorWidget::importSrt);
    connect(m_exportBtn, &QPushButton::clicked, this, &SubtitleEditorWidget::exportSrt);

    // 行右键：新增/删除字幕行（仅该视频字幕“已保存”后允许——识别/校对进行中改动会被覆盖）
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QTableWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
                QTableWidgetItem *item = m_table->itemAt(pos);
                if (item && m_table->selectionModel()->selectedRows().isEmpty())
                    m_table->selectRow(item->row()); // 点中未选的行先单选它
                const bool complete = !m_path.isEmpty()
                                      && SubtitleStore::instance().isComplete(m_path);
                QMenu menu(this);
                QAction *addAct = menu.addAction(QStringLiteral("在此处新增字幕行"));
                addAct->setEnabled(complete && item != nullptr);
                QAction *delAct = menu.addAction(QStringLiteral("删除所选行"));
                delAct->setEnabled(complete && !m_table->selectionModel()->selectedRows().isEmpty());
                if (!complete)
                    addAct->setToolTip(QStringLiteral("字幕识别/优化完成后才可增删行"));
                const QAction *chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
                if (chosen == addAct)
                    insertRowAfter(item ? item->row() : -1);
                else if (chosen == delAct)
                    deleteSelectedRows();
            });
}

void SubtitleEditorWidget::buildUi()
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    auto *top = new QHBoxLayout;
    top->setSpacing(10);
    // 字幕校对入口放在最显眼的位置：识别完成后不会自动跑，用户在这里主动触发
    m_polishBtn = new QPushButton(QStringLiteral("AI 校对字幕"), this);
    m_polishBtn->setToolTip(
        QStringLiteral("手动 AI 校对：修错别字、补标点（识别完成后不会自动执行，可反复重跑）"));
    // 翻译入口（2026-11-13 自子项目移植）：入队「翻译字幕」任务，译文回填到译文列
    m_translateBtn = new QPushButton(QStringLiteral("翻译字幕"), this);
    m_translateBtn->setToolTip(QStringLiteral(
        "整片字幕交云端翻译成目标语言（设置→通用），译文写入「译文」列；播放时原文+译文双行显示，导出 SRT 同步双语。可反复重跑"));
    m_importBtn = new QPushButton(QStringLiteral("导入 SRT"), this);
    m_exportBtn = new QPushButton(QStringLiteral("导出 SRT"), this);

    m_hintLabel = new QLabel(
        QStringLiteral("双击单元格可修改时间/文本/译文/关键词；双击序号跳转。填写关键词后播放即自动以高亮色显示关键词本身"),
        this);
    m_hintLabel->setStyleSheet(QStringLiteral("color:#9E9E9E;"));

    top->addStretch();
    top->addWidget(m_hintLabel);
    top->addStretch();
    top->addWidget(m_polishBtn);
    top->addWidget(m_translateBtn);
    top->addWidget(m_importBtn);
    top->addWidget(m_exportBtn);
    lay->addLayout(top);

    m_table = new QTableWidget(0, 6, this);
    UiHelpers::setupTable(m_table, {QStringLiteral("#"), QStringLiteral("开始"), QStringLiteral("结束"),
                                    QStringLiteral("文本"), QStringLiteral("译文"), QStringLiteral("关键词")},
                          QAbstractItemView::ExtendedSelection, true); // 字幕表可编辑
    m_table->horizontalHeader()->setSectionResizeMode(ColText, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(ColTranslation, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(ColKeyword, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColStart, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColEnd, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColIndex, QHeaderView::ResizeToContents);
    lay->addWidget(m_table, 1);
}

void SubtitleEditorWidget::setVideo(const QString &path)
{
    m_path = path;
    reload();
}

void SubtitleEditorWidget::reload()
{
    refreshTable();
}

void SubtitleEditorWidget::refreshFromStore()
{
    // 实时识别会 400ms 一次高频写库：正在编辑单元格时跳过本轮刷新，避免打断输入。
    // （行内编辑器打开时，焦点在表格内部的编辑控件上）
    QWidget *fw = m_table->focusWidget();
    const bool editing = fw && fw != m_table && m_table->isAncestorOf(fw);
    if (editing)
        return;
    refreshTable();
}

bool SubtitleEditorWidget::hasContent() const
{
    return SubtitleStore::instance().hasCues(m_path);
}

QVector<Subtitle::Cue> SubtitleEditorWidget::currentCues() const
{
    return SubtitleStore::instance().cues(m_path);
}

void SubtitleEditorWidget::refreshTable()
{
    m_loading = true;
    const QVector<Subtitle::Cue> cues = currentCues();
    m_hintLabel->setText(QStringLiteral("双击单元格可修改时间/文本/关键词；双击序号跳转"));

    // 增量刷新：实时识别每 400ms 高频写库，而每次通常只有尾部追加少量行。
    // 逐行比对找出第一个变化行，前缀行零改动（不重建 QTableWidgetItem），
    // 消除长视频下数千行 × 5 列的全表重建开销
    const int newRows = cues.size();
    const int common = qMin(m_table->rowCount(), newRows);
    int firstDiff = 0;
    while (firstDiff < common) {
        bool same = true;
        const Subtitle::Cue &c = cues.at(firstDiff);
        for (int col = ColIndex; col <= ColKeyword && same; ++col) {
            const QTableWidgetItem *it = m_table->item(firstDiff, col);
            if (!it || it->text() != cueCellText(c, col, firstDiff))
                same = false;
        }
        if (!same)
            break;
        ++firstDiff;
    }

    m_table->setRowCount(newRows); // 行数变少时同步截断（行内容已比对过，无需逐格清）
    for (int i = firstDiff; i < newRows; ++i) {
        const Subtitle::Cue &c = cues.at(i);
        for (int col = ColIndex; col <= ColKeyword; ++col) {
            QTableWidgetItem *it = m_table->item(i, col);
            const QString text = cueCellText(c, col, i);
            if (!it) {
                it = new QTableWidgetItem(text);
                if (col == ColIndex)
                    it->setFlags(it->flags() & ~Qt::ItemIsEditable);
                m_table->setItem(i, col, it);
            } else if (it->text() != text) {
                it->setText(text); // m_loading=true 期间 onCellChanged 不动作
            }
        }
    }
    m_loading = false;
}

void SubtitleEditorWidget::onCellChanged(int row, int column)
{
    if (m_loading || column < ColStart)
        return;
    QVector<Subtitle::Cue> cues = currentCues();
    if (row < 0 || row >= cues.size())
        return;
    auto *startItem = m_table->item(row, ColStart);
    auto *endItem = m_table->item(row, ColEnd);
    auto *textItem = m_table->item(row, ColText);
    auto *trItem = m_table->item(row, ColTranslation);
    auto *kwItem = m_table->item(row, ColKeyword);
    if (!startItem || !endItem || !textItem)
        return;

    // 时间格式校验：非法输入不再静默吞掉（曾解析成 -1 破坏时间轴排序），
    // 回退单元格为原值并给出可见提示
    const qint64 startMs = Subtitle::srtTimeToMs(startItem->text());
    const qint64 endMs = Subtitle::srtTimeToMs(endItem->text());
    if (startMs < 0 || endMs < 0) {
        m_loading = true;
        startItem->setText(Subtitle::msToSrtTime(cues.at(row).start));
        endItem->setText(Subtitle::msToSrtTime(cues.at(row).end));
        m_loading = false;
        flashHint(QStringLiteral("时间格式应为 HH:MM:SS（如 00:03:25），已还原"));
        return;
    }

    cues[row].start = startMs;
    cues[row].end = endMs;
    cues[row].text = textItem->text();
    if (trItem)
        cues[row].translation = trItem->text();

    if (kwItem)
        cues[row].keywords = kwItem->text().split(QRegularExpression(QStringLiteral("[，,、;；\\s]+")),
                                                  Qt::SkipEmptyParts);

    SubtitleStore::instance().setCues(m_path, cues);
    if (m_path.isEmpty())
        return;
    // 若本视频没有内容了，仍发信号让画面层清理
    emit contentChanged();
}

// 在所选行的下一行插入一条空白字幕（起始=所选行结束，2 秒长，可再编辑）
void SubtitleEditorWidget::insertRowAfter(int row)
{
    if (m_path.isEmpty())
        return;
    QVector<Subtitle::Cue> cues = currentCues();
    const int at = qBound(-1, row, cues.size() - 1); // -1 = 插到开头
    const qint64 start = (at >= 0 && at < cues.size()) ? cues.at(at).end
                                                       : (cues.isEmpty() ? 0 : cues.first().start);
    Subtitle::Cue c;
    c.start = qMax<qint64>(0, start);
    c.end = c.start + 2000;
    cues.insert(at + 1, c);
    SubtitleStore::instance().setCues(m_path, cues);
    refreshTable();
    emit contentChanged();
}

// 删除当前选中的字幕行
void SubtitleEditorWidget::deleteSelectedRows()
{
    if (m_path.isEmpty())
        return;
    const auto rows = m_table->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return;
    QVector<Subtitle::Cue> cues = currentCues();
    QList<int> toRemove;
    for (const QModelIndex &ix : rows) {
        if (ix.row() >= 0 && ix.row() < cues.size())
            toRemove << ix.row();
    }
    if (toRemove.isEmpty())
        return;
    std::sort(toRemove.begin(), toRemove.end(), std::greater<int>());
    for (int r : toRemove)
        cues.removeAt(r);
    SubtitleStore::instance().setCues(m_path, cues);
    refreshTable();
    emit contentChanged();
}

// 提示行短暂变红提示错误（2.5s 后恢复灰色的常驻提示文案）
void SubtitleEditorWidget::flashHint(const QString &message)
{
    m_hintLabel->setStyleSheet(QStringLiteral("color:#EF5350;"));
    m_hintLabel->setText(message);
    if (!m_hintResetTimer) {
        m_hintResetTimer = new QTimer(this);
        m_hintResetTimer->setSingleShot(true);
        connect(m_hintResetTimer, &QTimer::timeout, this, [this]() {
            m_hintLabel->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
            m_hintLabel->setText(QStringLiteral("双击单元格可修改时间/文本/关键词；双击序号跳转"));
        });
    }
    m_hintResetTimer->start(2500);
}

void SubtitleEditorWidget::importSrt()
{
    if (m_path.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("提示"), QStringLiteral("请先打开一个视频"));
        return;
    }
    const QString srt = QFileDialog::getOpenFileName(this, QStringLiteral("导入 SRT"), QString(),
                                                     QStringLiteral("字幕文件 (*.srt);;所有文件 (*)"));
    if (srt.isEmpty())
        return;
    if (SubtitleStore::instance().loadFromSrt(m_path, srt)) {
        refreshTable();
        emit contentChanged();
    } else {
        QMessageBox::warning(this, QStringLiteral("导入失败"), QStringLiteral("无法解析所选 SRT 文件"));
    }
}

void SubtitleEditorWidget::exportSrt()
{
    if (!hasContent()) {
        QMessageBox::information(this, QStringLiteral("提示"), QStringLiteral("当前视频还没有字幕"));
        return;
    }
    QString suggested;
    if (!m_path.isEmpty())
        suggested = QFileInfo(m_path).completeBaseName() + QStringLiteral(".srt");
    const QString srt = QFileDialog::getSaveFileName(this, QStringLiteral("导出 SRT"), suggested,
                                                     QStringLiteral("字幕文件 (*.srt)"));
    if (srt.isEmpty())
        return;
    if (SubtitleStore::instance().saveToSrt(m_path, srt))
        QMessageBox::information(this, QStringLiteral("导出成功"),
                                 QStringLiteral("已保存：%1").arg(srt));
    else
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法写入文件"));
}
