#include "knowledgepointspanel.h"

#include "logger.h"
#include "theme.h"

#include <QBrush>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {

// 出处时间（列表展示，MM:SS / HH:MM:SS）；0 = 未能定位，显示破折号而不是 00:00
QString hmsLabel(qint64 ms)
{
    if (ms <= 0)
        return QStringLiteral("—");
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

// "HH:MM:SS" / "MM:SS" → 毫秒；留空按 0；非法返回 false（与卡片编辑对话框同规则）
bool hmsToMs(const QString &text, qint64 *outMs)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) {
        *outMs = 0;
        return true;
    }
    const QStringList parts = t.split(QLatin1Char(':'));
    if (parts.size() < 2 || parts.size() > 3)
        return false;
    qint64 sec = 0;
    for (const QString &p : parts) {
        bool ok = false;
        const int v = p.toInt(&ok);
        if (!ok || v < 0)
            return false;
        sec = sec * 60 + v;
    }
    *outMs = sec * 1000;
    return true;
}

// 来源标记 → 界面文案（与主窗口聚合徽标口径一致）
QString sourceLabel(const QString &source)
{
    if (source == QLatin1String("summary"))
        return QStringLiteral("总结抽取");
    if (source == QLatin1String("clip"))
        return QStringLiteral("断点抽取");
    if (source == QLatin1String("cards"))
        return QStringLiteral("卡片管线");
    if (source == QLatin1String("manual"))
        return QStringLiteral("手动");
    return source.isEmpty() ? QStringLiteral("未知") : source;
}

} // namespace

KnowledgePointsPanel::KnowledgePointsPanel(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
    // 任一视频的知识点变化（单条增删改/整批抽取/移除课程）→ 重读当前视频列表
    connect(&KnowledgeStore::instance(), &KnowledgeStore::changed, this,
            [this]() { rebuild(); });
}

void KnowledgePointsPanel::buildUi()
{
    m_title = new QLabel(QStringLiteral("未打开视频"), this);
    m_title->setWordWrap(true);

    m_addBtn = new QPushButton(QStringLiteral("新增知识点"), this);
    m_addBtn->setToolTip(QStringLiteral(
        "手动添加一个知识点（术语/别名/出处时间/片段）；同样进入术语网与导图"));
    m_addBtn->setEnabled(false);

    // 过滤框：匹配术语/别名/片段（表格行与过滤后集合严格对齐，右键/双击定位不会错行）
    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(QStringLiteral("过滤：术语/别名/片段"));
    m_filterEdit->setClearButtonEnabled(true);

    auto *top = new QHBoxLayout;
    top->addWidget(m_addBtn);
    top->addWidget(m_filterEdit, 1);

    m_hint = new QLabel(this);
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral("color: #9aa4ad;"));

    // 条目表：术语 / 别名 / 出处 / 来源 / 片段
    m_table = new QTableWidget(this);
    m_table->setColumnCount(5);
    m_table->setHorizontalHeaderLabels({ QStringLiteral("术语"), QStringLiteral("别名"),
                                         QStringLiteral("出处"), QStringLiteral("来源"),
                                         QStringLiteral("片段") });
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setDefaultSectionSize(24);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setWordWrap(false);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(8, 6, 8, 6);
    lay->addWidget(m_title);
    lay->addLayout(top);
    lay->addWidget(m_hint);
    lay->addWidget(m_table, 1);

    connect(m_addBtn, &QPushButton::clicked, this, [this]() {
        if (m_path.isEmpty())
            return;
        KnowledgePoint p;
        p.path = m_path;
        p.source = QStringLiteral("manual");
        if (editPoint(p, true)) {
            if (KnowledgeStore::instance().addPoint(&p) < 0)
                QMessageBox::information(this, QStringLiteral("知识点"),
                                         QStringLiteral("该视频已有同名知识点，未重复添加"));
        }
    });
    // 右键：跳转出处/编辑/删除（行号按过滤后的显示集合定位）
    connect(m_table, &QTableWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const int row = m_table->rowAt(pos.y());
        if (row < 0 || row >= m_shown.size())
            return;
        m_table->selectRow(row);
        QMenu menu(m_table);
        QAction *jump = menu.addAction(QStringLiteral("跳转到该出处"));
        jump->setEnabled(m_shown[row].startMs > 0);
        QAction *edit = menu.addAction(QStringLiteral("编辑该知识点"));
        QAction *del = menu.addAction(QStringLiteral("删除该知识点"));
        QAction *chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
        if (chosen == jump && m_shown[row].startMs > 0) {
            emit seekRequested(m_shown[row].startMs);
        } else if (chosen == del) {
            KnowledgeStore::instance().removePoint(m_shown[row].id);
        } else if (chosen == edit) {
            KnowledgePoint p = m_shown[row];
            if (editPoint(p, false)
                && !KnowledgeStore::instance().updatePoint(p))
                QMessageBox::information(this, QStringLiteral("知识点"),
                                         QStringLiteral("术语与同视频其他条目重名，未保存"));
        }
    });
    // 双击行：出处时间列=跳转，其他列=编辑
    connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int row, int col) {
        if (row < 0 || row >= m_shown.size())
            return;
        if (col == 2) {
            if (m_shown[row].startMs > 0)
                emit seekRequested(m_shown[row].startMs);
            return;
        }
        KnowledgePoint p = m_shown[row];
        if (editPoint(p, false) && !KnowledgeStore::instance().updatePoint(p))
            QMessageBox::information(this, QStringLiteral("知识点"),
                                     QStringLiteral("术语与同视频其他条目重名，未保存"));
    });
    // 过滤框：输入即重铺（显示集合随之更新）
    connect(m_filterEdit, &QLineEdit::textChanged, this, [this](const QString &) { rebuild(); });
}

void KnowledgePointsPanel::setVideo(const QString &path, qint64 durationMs)
{
    Q_UNUSED(durationMs);
    if (m_path == path)
        return;
    m_path = path;
    m_title->setText(path.isEmpty() ? QStringLiteral("未打开视频")
                                    : QFileInfo(path).fileName());
    m_addBtn->setEnabled(!path.isEmpty());
    rebuild();
}

void KnowledgePointsPanel::rebuild()
{
    m_points = m_path.isEmpty() ? QVector<KnowledgePoint>()
                                : KnowledgeStore::instance().pointsFor(m_path);

    // 过滤（术语/别名/片段，大小写不敏感）；m_shown 与表格行严格对齐
    const QString needle = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
    m_shown.clear();
    for (const KnowledgePoint &p : m_points) {
        if (!needle.isEmpty() && !p.term.contains(needle, Qt::CaseInsensitive)
            && !p.snippet.contains(needle, Qt::CaseInsensitive)) {
            bool aliasHit = false;
            for (const QString &a : p.aliases) {
                if (a.contains(needle, Qt::CaseInsensitive)) {
                    aliasHit = true;
                    break;
                }
            }
            if (!aliasHit)
                continue;
        }
        m_shown << p;
    }

    m_table->setRowCount(m_shown.size());
    for (int r = 0; r < m_shown.size(); ++r) {
        const KnowledgePoint &p = m_shown[r];
        auto *term = new QTableWidgetItem(p.term);
        term->setData(Qt::UserRole, p.id); // 行 → 库内 id（编辑/删除定位）
        m_table->setItem(r, 0, term);
        m_table->setItem(r, 1, new QTableWidgetItem(p.aliases.join(QStringLiteral("、"))));
        // 出处时间着强调色提示可跳转（双击跳视频，见 buildUi 的 cellDoubleClicked）
        auto *time = new QTableWidgetItem(hmsLabel(p.startMs));
        time->setForeground(QBrush(Theme::colorAccent()));
        if (p.startMs > 0)
            time->setToolTip(QStringLiteral("双击跳转到该时间"));
        m_table->setItem(r, 2, time);
        m_table->setItem(r, 3, new QTableWidgetItem(sourceLabel(p.source)));
        m_table->setItem(r, 4, new QTableWidgetItem(p.snippet));
        if (!p.snippet.isEmpty())
            m_table->item(r, 4)->setToolTip(p.snippet);
    }

    if (m_path.isEmpty()) {
        m_hint->setText(QString());
    } else if (m_points.isEmpty()) {
        m_hint->setText(QStringLiteral(
            "暂无知识点：可用「抽取知识点」或 AI 生成，也可点「新增知识点」手动添加"));
    } else if (m_shown.isEmpty()) {
        m_hint->setText(QStringLiteral("没有匹配「%1」的知识点").arg(needle));
    } else {
        m_hint->setText(QStringLiteral(
            "双击出处时间跳转视频（— = 未定位到字幕时间）；双击其他列编辑；右键可跳转/编辑/删除"));
    }
}

// 表单对话框：术语/别名/出处时间/出处片段。确定后回填 p（source/path 由调用方维护）
bool KnowledgePointsPanel::editPoint(KnowledgePoint &p, bool isNew)
{
    QDialog dlg(this);
    dlg.setWindowTitle(isNew ? QStringLiteral("新增知识点") : QStringLiteral("编辑知识点"));
    dlg.setMinimumWidth(420);
    auto *lay = new QVBoxLayout(&dlg);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignRight);
    auto *term = new QLineEdit(p.term, &dlg);
    term->setPlaceholderText(QStringLiteral("知识点名（如：多模态）"));
    form->addRow(QStringLiteral("术语"), term);
    auto *aliases = new QLineEdit(p.aliases.join(QStringLiteral("、")), &dlg);
    aliases->setPlaceholderText(QStringLiteral("同义词/英文缩写，用 、 ， 分隔，可留空"));
    form->addRow(QStringLiteral("别名"), aliases);
    auto *time = new QLineEdit(&dlg);
    if (p.startMs > 0)
        time->setText(hmsLabel(p.startMs));
    time->setPlaceholderText(QStringLiteral("HH:MM:SS 或 MM:SS，留空=无"));
    form->addRow(QStringLiteral("出处时间"), time);
    auto *snippet = new QPlainTextEdit(p.snippet, &dlg);
    snippet->setPlaceholderText(QStringLiteral("出处片段/说明（检索与术语网详情用）"));
    snippet->setMinimumHeight(88);
    form->addRow(QStringLiteral("片段"), snippet);
    lay->addLayout(form);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);

    while (dlg.exec() == QDialog::Accepted) {
        if (term->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("知识点"), QStringLiteral("术语不能为空"));
            continue;
        }
        qint64 ms = 0;
        if (!hmsToMs(time->text(), &ms)) {
            QMessageBox::warning(&dlg, QStringLiteral("知识点"),
                                 QStringLiteral("时间格式不正确，请用 HH:MM:SS 或 MM:SS"));
            continue;
        }
        p.term = term->text().trimmed();
        p.aliases.clear();
        const QStringList raw = aliases->text().split(
            QRegularExpression(QStringLiteral("[、，,;；/]+")), Qt::SkipEmptyParts);
        for (const QString &a : raw)
            if (!a.trimmed().isEmpty())
                p.aliases << a.trimmed();
        p.startMs = ms;
        p.snippet = snippet->toPlainText().trimmed();
        return true;
    }
    return false;
}
