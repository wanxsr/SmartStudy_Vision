#include "silencewidgets.h"

#include "clipstore.h" // clipHms
#include "silencestore.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

SilencePanelWidget::SilencePanelWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    auto *row1 = new QHBoxLayout;
    m_btnAnalyze = new QPushButton(QStringLiteral("分析当前视频静音"), this);
    m_btnAnalyze->setToolTip(QStringLiteral("调用 ffmpeg silencedetect 找出明显静音段（需本机装有 ffmpeg）"));
    m_autoSkipChk = new QCheckBox(QStringLiteral("自动跳过静音"), this);
    m_autoSkipChk->setToolTip(QStringLiteral("播放到静音段时自动快进到该段结束"));
    m_info = new QLabel(this);
    m_info->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
    row1->addWidget(m_btnAnalyze);
    row1->addWidget(m_autoSkipChk);
    row1->addWidget(m_info, 1);
    lay->addLayout(row1);

    m_table = new QTableWidget(0, 3, this);
    m_table->setHorizontalHeaderLabels({QStringLiteral("开始"), QStringLiteral("结束"),
                                        QStringLiteral("时长")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setAlternatingRowColors(true);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    // 跳转/清空已移到表格行的右键菜单
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QTableWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
                QTableWidgetItem *item = m_table->itemAt(pos);
                QMenu menu(this);
                QAction *jumpAct = menu.addAction(QStringLiteral("跳到该段"));
                jumpAct->setEnabled(item != nullptr);
                menu.addSeparator();
                QAction *clearAct = menu.addAction(QStringLiteral("清空结果"));
                clearAct->setEnabled(m_table->rowCount() > 0);
                const QAction *chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
                if (!chosen)
                    return;
                if (chosen == jumpAct && item)
                    emit jumpRequested(item->data(Qt::UserRole).toLongLong());
                else if (chosen == clearAct)
                    emit clearRequested();
            });
    lay->addWidget(m_table, 1);

    connect(m_btnAnalyze, &QPushButton::clicked, this,
            [this]() { emit analyzeRequested(m_path); });
    connect(m_autoSkipChk, &QCheckBox::toggled, this,
            [this](bool on) { emit autoSkipToggled(on); });
    connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        QTableWidgetItem *it = m_table->item(row, 0);
        if (it)
            emit jumpRequested(it->data(Qt::UserRole).toLongLong());
    });

    connect(&SilenceStore::instance(), &SilenceStore::silenceChanged, this,
            [this](const QString &path) {
                if (path == m_path)
                    reload();
            });

    setVideoPath(QString());
}

void SilencePanelWidget::setVideoPath(const QString &path)
{
    m_path = path;
    m_autoSkipChk->setEnabled(!path.isEmpty());
    reload();
}

void SilencePanelWidget::setAnalyzing(bool on)
{
    m_analyzing = on;
    m_btnAnalyze->setText(on ? QStringLiteral("正在分析…") : QStringLiteral("分析当前视频静音"));
    m_btnAnalyze->setEnabled(!on && !m_path.isEmpty());
    if (on)
        m_info->setText(QStringLiteral("分析中，请稍候…"));
}

bool SilencePanelWidget::autoSkip() const
{
    return m_autoSkipChk->isChecked();
}

void SilencePanelWidget::setAutoSkip(bool on)
{
    QSignalBlocker blocker(m_autoSkipChk);
    m_autoSkipChk->setChecked(on);
}

void SilencePanelWidget::reload()
{
    m_table->setRowCount(0);
    if (m_path.isEmpty()) {
        m_info->setText(QStringLiteral("请先打开一个视频"));
        return;
    }
    const QVector<SilenceRange> ranges = SilenceStore::instance().ranges(m_path);
    m_table->setRowCount(ranges.size());
    qint64 total = 0;
    for (int i = 0; i < ranges.size(); ++i) {
        const SilenceRange &r = ranges.at(i);
        total += r.duration();
        auto *s = new QTableWidgetItem(clipHms(r.start));
        s->setData(Qt::UserRole, static_cast<qlonglong>(r.start));
        auto *e = new QTableWidgetItem(clipHms(r.end));
        e->setData(Qt::UserRole, static_cast<qlonglong>(r.end));
        auto *d = new QTableWidgetItem(QStringLiteral("%1 秒")
                                           .arg(static_cast<double>(r.duration()) / 1000.0, 0, 'f', 1));
        m_table->setItem(i, 0, s);
        m_table->setItem(i, 1, e);
        m_table->setItem(i, 2, d);
    }
    m_info->setText(m_path.isEmpty() ? QString()
                                     : QStringLiteral("共 %1 段静音，合计约 %2 秒")
                                           .arg(ranges.size())
                                           .arg(static_cast<double>(total) / 1000.0, 0, 'f', 1));
    if (!m_path.isEmpty())
        m_btnAnalyze->setEnabled(!m_analyzing);
}
