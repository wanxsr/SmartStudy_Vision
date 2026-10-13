#include "cardeditdialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QRegularExpression>
#include <QTextEdit>
#include <QVBoxLayout>

namespace {

// "HH:MM:SS" / "MM:SS" → 毫秒；留空按 0（无时间归属）；非法返回 false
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

// 关键词按中英分隔符拆开（顿号/逗号/分号/斜杠），去空去重
QStringList splitKeywords(const QString &text)
{
    QStringList out;
    const QStringList raw = text.split(QRegularExpression(QStringLiteral("[、，,;；/]+")),
                                       Qt::SkipEmptyParts);
    for (const QString &k : raw) {
        const QString s = k.trimmed();
        if (!s.isEmpty() && !out.contains(s))
            out << s;
    }
    return out;
}

} // namespace

CardEditDialog::CardEditDialog(QWidget *parent)
    : QDialog(parent)
{
    auto *lay = new QVBoxLayout(this);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignRight);

    m_type = new QComboBox(this);
    m_type->addItem(QStringLiteral("分段"), int(KnowledgeCard::Segment));
    m_type->addItem(QStringLiteral("答疑"), int(KnowledgeCard::Qa));
    m_type->addItem(QStringLiteral("断点"), int(KnowledgeCard::Breakpoint));
    m_type->addItem(QStringLiteral("总览"), int(KnowledgeCard::Overview));
    form->addRow(QStringLiteral("类型"), m_type);

    m_subType = new QComboBox(this);
    m_subType->addItem(QStringLiteral("总结"), QStringLiteral("summary"));
    m_subType->addItem(QStringLiteral("重点"), QStringLiteral("keypoint"));
    m_subType->addItem(QStringLiteral("概念"), QStringLiteral("concept"));
    m_subType->addItem(QStringLiteral("公式"), QStringLiteral("formula"));
    m_subType->addItem(QStringLiteral("例题"), QStringLiteral("example"));
    m_subType->addItem(QStringLiteral("提问"), QStringLiteral("question"));
    form->addRow(QStringLiteral("细类"), m_subType);

    m_title = new QLineEdit(this);
    m_title->setPlaceholderText(QStringLiteral("简短标题（术语/问题名）"));
    form->addRow(QStringLiteral("标题"), m_title);

    m_summary = new QTextEdit(this);
    m_summary->setPlaceholderText(QStringLiteral("核心概括，可含 [HH:MM:SS] 时间引用（点击可跳转视频）"));
    m_summary->setMinimumHeight(72);
    form->addRow(QStringLiteral("摘要"), m_summary);

    m_detail = new QTextEdit(this);
    m_detail->setPlaceholderText(QStringLiteral("可选：详细讲解/推导/解题步骤"));
    m_detail->setMinimumHeight(96);
    form->addRow(QStringLiteral("详解"), m_detail);

    m_keywords = new QLineEdit(this);
    m_keywords->setPlaceholderText(QStringLiteral("用 、 ， , ; 分隔，可留空"));
    form->addRow(QStringLiteral("关键词"), m_keywords);

    m_start = new QLineEdit(this);
    m_start->setPlaceholderText(QStringLiteral("HH:MM:SS 或 MM:SS，留空=无"));
    m_end = new QLineEdit(this);
    m_end->setPlaceholderText(QStringLiteral("同上，留空=无"));
    auto *timeRow = new QHBoxLayout;
    timeRow->addWidget(m_start);
    timeRow->addWidget(new QLabel(QStringLiteral("—"), this));
    timeRow->addWidget(m_end);
    form->addRow(QStringLiteral("起止时间"), timeRow);

    lay->addLayout(form);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(btns, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(btns);
}

void CardEditDialog::loadCard(const KnowledgeCard &card)
{
    m_type->setCurrentIndex(m_type->findData(int(card.type)));

    const int sub = m_subType->findData(card.subType);
    if (sub >= 0)
        m_subType->setCurrentIndex(sub);
    else if (!card.subType.isEmpty())
        m_subType->addItem(card.subType, card.subType); // 库里的自定义细类原样保留

    m_title->setText(card.title);
    m_summary->setPlainText(card.summary);
    m_detail->setPlainText(card.detail);
    m_keywords->setText(card.keywords.join(QStringLiteral("、")));
    const auto toText = [](qint64 ms) {
        if (ms <= 0)
            return QString();
        const qint64 sec = ms / 1000;
        const qint64 h = sec / 3600;
        return h > 0 ? QString::number(h) + QStringLiteral(":%1:%2")
                           .arg(int((sec % 3600) / 60), 2, 10, QLatin1Char('0'))
                           .arg(int(sec % 60), 2, 10, QLatin1Char('0'))
                     : QString::number(int(sec / 60)) + QStringLiteral(":%1")
                           .arg(int(sec % 60), 2, 10, QLatin1Char('0'));
    };
    m_start->setText(toText(card.startMs));
    m_end->setText(toText(card.endMs));
}

KnowledgeCard CardEditDialog::fillCard(const KnowledgeCard &base) const
{
    KnowledgeCard c = base;
    c.type = m_type->currentData().toInt();
    c.subType = m_subType->currentData().toString();
    c.title = m_title->text().trimmed();
    c.summary = m_summary->toPlainText().trimmed();
    c.detail = m_detail->toPlainText().trimmed();
    c.keywords = splitKeywords(m_keywords->text());
    qint64 ms = 0;
    hmsToMs(m_start->text(), &ms);
    c.startMs = ms;
    hmsToMs(m_end->text(), &ms);
    c.endMs = ms;
    return c;
}

void CardEditDialog::accept()
{
    if (m_title->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("知识卡片"), QStringLiteral("标题不能为空"));
        m_title->setFocus();
        return;
    }
    qint64 start = 0, end = 0;
    if (!hmsToMs(m_start->text(), &start) || !hmsToMs(m_end->text(), &end)) {
        QMessageBox::warning(this, QStringLiteral("知识卡片"),
                             QStringLiteral("时间格式不正确，请用 HH:MM:SS 或 MM:SS"));
        return;
    }
    if (end > 0 && end < start) {
        QMessageBox::warning(this, QStringLiteral("知识卡片"),
                             QStringLiteral("结束时间早于开始时间"));
        return;
    }
    QDialog::accept();
}

bool editKnowledgeCard(QWidget *parent, KnowledgeCard &card, bool isNew)
{
    CardEditDialog dlg(parent);
    dlg.setWindowTitle(isNew ? QStringLiteral("新增知识卡片") : QStringLiteral("编辑知识卡片"));
    dlg.loadCard(card);
    if (dlg.exec() != QDialog::Accepted)
        return false;
    card = dlg.fillCard(card);
    return true;
}
