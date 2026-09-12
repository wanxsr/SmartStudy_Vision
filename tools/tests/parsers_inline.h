// GENERATED from src/llm/llmutils.cpp + src/subtitle/textpolisher.cpp — do not edit
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QRegularExpression>
#include <algorithm>

namespace LlmUtilsGen {
QString stripAnsi(const QString &s)
{
    static const QRegularExpression ansiRe(QStringLiteral("\\x1b\\[[0-9;]*m"));
    QString t = s;
    t.remove(ansiRe);
    return t;
}
QHash<int, QString> parseNumberedLineMap(const QString &out)
{
    static const QRegularExpression re(QStringLiteral("^\\s*(\\d+)\\s*[.、:：)）]\\s*(.+)$"));
    QHash<int, QString> map;
    const QStringList lines = out.split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = stripAnsi(raw);
        const QRegularExpressionMatch m = re.match(line.trimmed());
        if (!m.hasMatch())
            continue;
        bool ok = false;
        const int idx = m.captured(1).toInt(&ok);
        if (ok && idx >= 1)
            map[idx] = m.captured(2).trimmed();
    }
    return map;
}
QVector<QString> parseNumberedLines(const QString &out, int expected)
{
    const QHash<int, QString> byIndex = parseNumberedLineMap(out);
    QVector<QString> result(expected);
    for (int i = 0; i < expected; ++i) {
        const QHash<int, QString>::const_iterator it = byIndex.constFind(i + 1);
        if (it == byIndex.cend())
            return {}; // 有缺行 → 整批不可信
        result[i] = it.value();
    }
    return result;
}
}

namespace EditGuard {
int editDistance(const QString &a, const QString &b)
{
    const int n = a.size(), m = b.size();
    if (n == 0)
        return m;
    if (m == 0)
        return n;
    QVector<int> prev(m + 1), cur(m + 1);
    for (int j = 0; j <= m; ++j)
        prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = qMin(qMin(cur[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
        }
        std::swap(prev, cur);
    }
    return prev[m];
}
bool editDistanceWithinLimit(const QString &orig, const QString &corr)
{
    return editDistance(orig, corr) <= qMax(2, orig.size() / 3);
}
}
