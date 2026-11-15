#include "bibexporter.h"

#include "pdfdocstore.h"

#include <QFileInfo>
#include <QRegularExpression>

namespace BibExporter {

Meta guessMeta(const QString &firstPageText, const QString &pdfPath)
{
    Meta m;
    // 标题：arXiv 惯例首页 1~3 行（居中大字）。取前 3 个非空行中"最长者"拼前两行，
    // 截断到 200 字（防止把摘要当标题）
    QStringList headLines;
    const QStringList lines = firstPageText.split(QLatin1Char('\n'));
    for (const QString &l : lines) {
        const QString t = l.trimmed();
        if (t.isEmpty())
            continue;
        headLines << t;
        if (headLines.size() >= 3)
            break;
    }
    if (!headLines.isEmpty())
        m.title = (headLines.size() >= 2 ? headLines.at(0) + QLatin1Char(' ') + headLines.at(1)
                                         : headLines.first())
                      .left(200);
    // 作者行：标题后的第一行常是 "Author1, Author2, ..."——抽姓名式词组
    for (int i = headLines.size(); i < lines.size() && m.author.isEmpty(); ++i) {
        const QString t = lines.at(i).trimmed();
        if (t.isEmpty())
            continue;
        // 粗判：行内 ≥2 个 "大写词" 且含逗号或 and → 像作者行
        static const QRegularExpression nameWord(QStringLiteral("[A-Z][a-z]+"));
        if ((t.contains(QLatin1Char(',')) || t.contains(QStringLiteral(" and ")))
            && nameWord.globalMatch(t).hasNext() && t.size() < 300)
            m.author = t;
        break; // 只看标题后第一行
    }
    // 年份：首页找 19xx/20xx（优先含月词的行——摘要脚注/提交日期）
    static const QRegularExpression yearRe(QStringLiteral("\\b(19|20)\\d{2}\\b"));
    for (const QString &l : lines) {
        const auto match = yearRe.match(l);
        if (match.hasMatch()) {
            m.year = match.captured(0);
            break;
        }
    }
    // journal/venue：常见 "In Proceedings"/"arXiv preprint" 行
    for (const QString &l : lines) {
        if (l.contains(QStringLiteral("arXiv preprint"))) {
            m.journal = QStringLiteral("arXiv preprint");
            break;
        }
        if (l.contains(QStringLiteral("Proceedings"))) {
            m.journal = l.trimmed().left(150);
            break;
        }
    }
    // bib key：路径基名的 [a-z0-9]+ 前缀 + 年份（如 1706.03762 → g037622016? 简化为
    // 基名去符号小写 + 年份，唯一且可读即可）
    QString base = QFileInfo(pdfPath).completeBaseName().toLower();
    static const QRegularExpression nonAlnum(QStringLiteral("[^a-z0-9]+"));
    base.remove(nonAlnum);
    m.key = QStringLiteral("%1%2").arg(base.left(24), m.year);
    return m;
}

QString bibtexEscape(QString v)
{
    v.replace(QLatin1Char('{'), QStringLiteral("\\{"));
    v.replace(QLatin1Char('}'), QStringLiteral("\\}"));
    return v;
}

QString toBibtex(const QStringList &pdfPaths)
{
    QString out;
    for (const QString &pdf : pdfPaths) {
        const Meta m = guessMeta(PdfDocStore::instance().pagesFor(pdf).value(0).text, pdf);
        out += QStringLiteral("@misc{%1,\n").arg(m.key);
        if (!m.title.isEmpty())
            out += QStringLiteral("  title     = {%1},\n").arg(bibtexEscape(m.title));
        if (!m.author.isEmpty())
            out += QStringLiteral("  author    = {%1},\n").arg(bibtexEscape(m.author));
        if (!m.year.isEmpty())
            out += QStringLiteral("  year      = {%1},\n").arg(m.year);
        if (!m.journal.isEmpty())
            out += QStringLiteral("  journal   = {%1},\n").arg(bibtexEscape(m.journal));
        out += QStringLiteral("  note      = {文献库：%1}\n").arg(bibtexEscape(pdf));
        out += QStringLiteral("}\n\n");
    }
    return out;
}

QString toRis(const QStringList &pdfPaths)
{
    QString out;
    for (const QString &pdf : pdfPaths) {
        const Meta m = guessMeta(PdfDocStore::instance().pagesFor(pdf).value(0).text, pdf);
        out += QStringLiteral("TY  - GEN\n");
        if (!m.title.isEmpty())
            out += QStringLiteral("TI  - %1\n").arg(m.title);
        if (!m.author.isEmpty()) {
            const QStringList authors = m.author.split(
                QRegularExpression(QStringLiteral("[,;]| and ")), Qt::SkipEmptyParts);
            for (const QString &a : authors)
                out += QStringLiteral("AU  - %1\n").arg(a.trimmed());
        }
        if (!m.year.isEmpty())
            out += QStringLiteral("PY  - %1\n").arg(m.year);
        if (!m.journal.isEmpty())
            out += QStringLiteral("JO  - %1\n").arg(m.journal);
        out += QStringLiteral("N1  - 文献库：%1\n").arg(pdf);
        out += QStringLiteral("ER  - \n\n");
    }
    return out;
}

} // namespace BibExporter
