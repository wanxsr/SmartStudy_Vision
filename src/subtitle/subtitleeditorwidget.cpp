#include "subtitleeditorwidget.h"

#include "subtitlestore.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
enum Column { ColIndex = 0, ColStart, ColEnd, ColText, ColKeyword };
constexpr int kStartCol = ColStart;

// 显示/编辑用：只到 时:分:秒，不带毫秒（内部仍按毫秒存储，保证对齐精确）
inline QString hmsTime(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const int h = static_cast<int>(ms / 3600000);
    const int m = static_cast<int>((ms % 3600000) / 60000);
    const int s = static_cast<int>((ms % 60000) / 1000);
    return QStringLiteral("%1:%2:%3")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}
}

SubtitleEditorWidget::SubtitleEditorWidget(QWidget *parent)
    : QWidget(parent)
{
    buildUi();

    connect(m_highlightCheck, &QCheckBox::toggled, this, [this](bool on) {
        // 颜色以「设置→字体」的关键词颜色为准，这里只发开关
        emit highlightChanged(QColor(), on);
    });
    connect(m_table, &QTableWidget::cellChanged, this, &SubtitleEditorWidget::onCellChanged);
    connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int row, int column) {
        if (column == ColIndex) {
            const QVector<Subtitle::Cue> cues = currentCues();
            if (row >= 0 && row < cues.size())
                emit seekRequested(cues.at(row).start);
        }
    });
    connect(m_importBtn, &QPushButton::clicked, this, &SubtitleEditorWidget::importSrt);
    connect(m_exportBtn, &QPushButton::clicked, this, &SubtitleEditorWidget::exportSrt);
}

void SubtitleEditorWidget::buildUi()
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    auto *top = new QHBoxLayout;
    top->setSpacing(10);
    m_highlightCheck = new QCheckBox(QStringLiteral("关键词高亮"), this);
    m_highlightCheck->setChecked(false);
    m_importBtn = new QPushButton(QStringLiteral("导入 SRT"), this);
    m_exportBtn = new QPushButton(QStringLiteral("导出 SRT"), this);

    m_hintLabel = new QLabel(QStringLiteral("双击单元格可修改时间/文本/关键词；双击序号跳转"), this);
    m_hintLabel->setStyleSheet(QStringLiteral("color:#9E9E9E;"));

    top->addWidget(m_highlightCheck);
    top->addStretch();
    top->addWidget(m_hintLabel);
    top->addStretch();
    top->addWidget(m_importBtn);
    top->addWidget(m_exportBtn);
    lay->addLayout(top);

    m_table = new QTableWidget(0, 5, this);
    m_table->setHorizontalHeaderLabels({QStringLiteral("#"), QStringLiteral("开始"), QStringLiteral("结束"),
                                        QStringLiteral("文本"), QStringLiteral("关键词")});
    m_table->horizontalHeader()->setSectionResizeMode(ColText, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(ColKeyword, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColStart, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColEnd, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColIndex, QHeaderView::ResizeToContents);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setAlternatingRowColors(true);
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
    m_table->setRowCount(cues.size());
    for (int i = 0; i < cues.size(); ++i) {
        const Subtitle::Cue &c = cues.at(i);
        auto makeItem = [](const QString &text, bool editable = true) {
            auto *it = new QTableWidgetItem(text);
            if (!editable)
                it->setFlags(it->flags() & ~Qt::ItemIsEditable);
            return it;
        };
        m_table->setItem(i, ColIndex, makeItem(QString::number(i + 1), false));
        m_table->setItem(i, ColStart, makeItem(hmsTime(c.start)));
        m_table->setItem(i, ColEnd, makeItem(hmsTime(c.end)));
        m_table->setItem(i, ColText, makeItem(c.text));
        m_table->setItem(i, ColKeyword, makeItem(c.keywords.join(QStringLiteral("、"))));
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
    auto *kwItem = m_table->item(row, ColKeyword);
    if (!startItem || !endItem || !textItem)
        return;

    cues[row].start = Subtitle::srtTimeToMs(startItem->text());
    cues[row].end = Subtitle::srtTimeToMs(endItem->text());
    cues[row].text = textItem->text();

    if (kwItem)
        cues[row].keywords = kwItem->text().split(QRegularExpression(QStringLiteral("[，,、;；\\s]+")),
                                                  Qt::SkipEmptyParts);

    SubtitleStore::instance().setCues(m_path, cues);
    if (m_path.isEmpty())
        return;
    // 若本视频没有内容了，仍发信号让画面层清理
    emit contentChanged();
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
