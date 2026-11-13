#include "courselistview.h"

#include "theme.h"

#include <QDateTime>
#include <QFileInfo>
#include <QIcon>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QHBoxLayout>
#include <QVBoxLayout>

namespace {
constexpr int kPathRole = Qt::UserRole;
constexpr int kStatusRole = Qt::UserRole + 1;
constexpr int kBaseNameRole = Qt::UserRole + 2;

QString playedSuffix(qint64 ms)
{
    if (ms < 0)
        return QStringLiteral("未知");
    const qint64 s = ms / 1000;
    return QStringLiteral("%1:%2:%3")
        .arg(s / 3600, 2, 10, QLatin1Char('0'))
        .arg((s % 3600) / 60, 2, 10, QLatin1Char('0'))
        .arg(s % 60, 2, 10, QLatin1Char('0'));
}
}

CourseListView::CourseListView(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
    connect(m_search, &QLineEdit::textChanged, this, &CourseListView::onSearchChanged);
    connect(m_list, &QListWidget::itemDoubleClicked, this,
            &CourseListView::onItemDoubleClicked);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_list, &QListWidget::customContextMenuRequested, this,
            &CourseListView::showContextMenu);
}

void CourseListView::buildUi()
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(QStringLiteral("搜索视频…"));
    m_search->setClearButtonEnabled(true);
    m_search->setMaximumHeight(26);
    lay->addWidget(m_search);

    m_list = new QListWidget(this);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setUniformItemSizes(true);
    lay->addWidget(m_list, 1);
}

QIcon CourseListView::statusIcon(Status status) const
{
    // 语义色统一取自 theme.h（此前与任务面板各自一套红绿，同义不同色）
    QColor color;
    switch (status) {
    case Processing:
        color = Theme::colorPending();
        break;
    case Done:
        color = Theme::colorSuccess();
        break;
    case Failed:
        color = Theme::colorDanger();
        break;
    case Normal:
    default:
        color = Theme::colorHint();
        break;
    }
    QPixmap pm(14, 14);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(color);
    p.setPen(QPen(color.darker(120), 1));
    p.drawEllipse(1, 1, 11, 11);
    return QIcon(pm);
}

void CourseListView::addPath(const QString &path, Status status)
{
    if (hasPath(path))
        return;
    auto *item = new QListWidgetItem(QFileInfo(path).fileName(), m_list);
    item->setToolTip(path);
    item->setData(kPathRole, path);
    item->setData(kStatusRole, static_cast<int>(status));
    item->setData(kBaseNameRole, item->text());
    item->setIcon(statusIcon(status));
    m_list->addItem(item);
}

void CourseListView::addPaths(const QStringList &paths, Status status)
{
    for (const QString &p : paths)
        addPath(p, status);
}

bool CourseListView::hasPath(const QString &path) const
{
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(kPathRole).toString() == path)
            return true;
    }
    return false;
}

void CourseListView::setStatus(const QString &path, Status status)
{
    for (int i = 0; i < m_list->count(); ++i) {
        auto *item = m_list->item(i);
        if (item->data(kPathRole).toString() == path) {
            item->setData(kStatusRole, static_cast<int>(status));
            item->setIcon(statusIcon(status));
            return;
        }
    }
}

void CourseListView::removePath(const QString &path)
{
    for (int i = m_list->count() - 1; i >= 0; --i) {
        if (m_list->item(i)->data(kPathRole).toString() == path)
            delete m_list->takeItem(i);
    }
}

void CourseListView::clearAll()
{
    m_list->clear();
}

QStringList CourseListView::paths() const
{
    QStringList result;
    for (int i = 0; i < m_list->count(); ++i)
        result << m_list->item(i)->data(kPathRole).toString();
    return result;
}

QStringList CourseListView::selectedPaths() const
{
    QStringList result;
    const auto items = m_list->selectedItems();
    for (QListWidgetItem *item : items)
        result << item->data(kPathRole).toString();
    return result;
}

QString CourseListView::pathAt(int row) const
{
    if (row < 0 || row >= m_list->count())
        return QString();
    return m_list->item(row)->data(kPathRole).toString();
}

int CourseListView::count() const
{
    return m_list->count();
}

void CourseListView::applyPlayed(const QString &path, qint64 resumeMs, qint64 durationMs,
                                 int playCount, qint64 updatedAt)
{
    for (int i = 0; i < m_list->count(); ++i) {
        auto *item = m_list->item(i);
        if (item->data(kPathRole).toString() != path)
            continue;
        const QString baseName = item->data(kBaseNameRole).toString();
        item->setText(baseName.isEmpty() ? item->text() : QStringLiteral("✓ %1").arg(baseName));

        QString tip = path;
        if (resumeMs > 5000) {
            tip += QStringLiteral("\n已播至 %1").arg(playedSuffix(resumeMs));
            if (durationMs > 0)
                tip += QStringLiteral(" / 共 %1").arg(playedSuffix(durationMs));
        }
        if (playCount > 0)
            tip += QStringLiteral("\n播放 %1 次").arg(playCount);
        if (updatedAt > 0)
            tip += QStringLiteral("\n上次播放 %1")
                       .arg(QDateTime::fromMSecsSinceEpoch(updatedAt)
                                .toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        item->setToolTip(tip);
        return;
    }
}

void CourseListView::clearPlayedMark(const QString &path)
{
    for (int i = 0; i < m_list->count(); ++i) {
        auto *item = m_list->item(i);
        if (item->data(kPathRole).toString() != path)
            continue;
        const QString baseName = item->data(kBaseNameRole).toString();
        if (!baseName.isEmpty())
            item->setText(baseName);
        item->setToolTip(path);
        return;
    }
}

void CourseListView::onSearchChanged(const QString &text)
{
    const QString needle = text.trimmed();
    for (int i = 0; i < m_list->count(); ++i) {
        auto *item = m_list->item(i);
        const bool visible = needle.isEmpty() || item->text().contains(needle, Qt::CaseInsensitive);
        item->setHidden(!visible);
    }
}

void CourseListView::onItemDoubleClicked(QListWidgetItem *item)
{
    if (item)
        emit fileActivated(item->data(kPathRole).toString());
}

void CourseListView::showContextMenu(const QPoint &pos)
{
    auto *item = m_list->itemAt(pos);
    if (!item)
        return;

    // 让被右键的项处于选中状态（若不在此前选区中则单选它）
    if (!item->isSelected()) {
        m_list->clearSelection();
        item->setSelected(true);
    }
    m_list->setCurrentItem(item);

    const bool multi = m_list->selectedItems().size() > 1;
    const QString clickedPath = item->data(kPathRole).toString();

    QMenu menu(this);
    if (multi) {
        menu.addAction(QStringLiteral("批量处理（生成字幕+标签）"))->setData(QStringLiteral("batch"));
        menu.addAction(QStringLiteral("批量 AI 优化字幕"))->setData(QStringLiteral("polishMulti"));
        menu.addAction(QStringLiteral("批量翻译字幕（双语）"))->setData(QStringLiteral("translateMulti"));
        menu.addAction(QStringLiteral("批量生成思维导图"))->setData(QStringLiteral("mindmapMulti"));
        menu.addSeparator();
        menu.addAction(QStringLiteral("移除所选"))->setData(QStringLiteral("removeMulti"));
    } else {
        menu.addAction(QStringLiteral("播放"))->setData(QStringLiteral("play"));
        menu.addSeparator();
        menu.addAction(QStringLiteral("生成字幕"))->setData(QStringLiteral("subtitle"));
        menu.addAction(QStringLiteral("AI 优化字幕"))->setData(QStringLiteral("polish"));
        menu.addAction(QStringLiteral("翻译字幕（双语）"))->setData(QStringLiteral("translate"));
        menu.addAction(QStringLiteral("检测标签"))->setData(QStringLiteral("detect"));
        menu.addAction(QStringLiteral("抽取知识点"))->setData(QStringLiteral("knowledge"));
        menu.addAction(QStringLiteral("生成知识卡片"))->setData(QStringLiteral("cards"));
        menu.addAction(QStringLiteral("应用画质增强"))->setData(QStringLiteral("enhance"));
        menu.addAction(QStringLiteral("生成AI画质副本（增强/超分/插帧）"))
            ->setData(QStringLiteral("remaster"));
        menu.addAction(QStringLiteral("关联讲义/论文 PDF…"))->setData(QStringLiteral("linkpdf"));
        menu.addSeparator();
        menu.addAction(QStringLiteral("移除"))->setData(QStringLiteral("remove"));
    }
    QAction *chosen = menu.exec(m_list->mapToGlobal(pos));
    if (!chosen)
        return;
    const QString action = chosen->data().toString();
    emit actionRequested(clickedPath, action);
}
