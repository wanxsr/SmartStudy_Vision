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
QVector<QString> splitMergedNumberedLines(const QString &text, int expected)
{
    if (expected <= 0)
        return {};
    const QRegularExpression sep(QStringLiteral("[.、:：)）]"));
    // 行号 k 的全部候选标记位置：数字 k 后紧跟分隔符；无数字前缀的排在前
    const auto candidatesOf = [&text, &sep](int k, int from) {
        const QString numStr = QString::number(k);
        QVector<int> plain;
        QVector<int> digitPrev;
        int searchFrom = from;
        while (searchFrom >= 0) {
            const int idx = text.indexOf(numStr, searchFrom);
            if (idx < 0)
                break;
            searchFrom = idx + 1;
            const int after = idx + numStr.size();
            if (after >= text.size() || !sep.match(text.mid(after, 1)).hasMatch())
                continue;
            (idx > 0 && text.at(idx - 1).isDigit() ? digitPrev : plain) << idx;
        }
        return plain + digitPrev;
    };
    QVector<QString> result(expected);
    // 回溯放置 k..expected：某一步选错（行内伪标记）会导致后续行号找不到，回溯换候选
    const std::function<bool(int, int)> place = [&](int k, int from) -> bool {
        if (k > expected) {
            result[expected - 1] = text.mid(from).trimmed();
            return true;
        }
        const QVector<int> cands = candidatesOf(k, from);
        for (const int idx : cands) {
            if (k > 1)
                result[k - 2] = text.mid(from, idx - from).trimmed();
            if (place(k + 1, idx + QString::number(k).size() + 1))
                return true;
        }
        return false;
    };
    if (!place(1, 0))
        return {};
    return result;
}
QVector<QString> parseNumberedLines(const QString &out, int expected)
{
    const QHash<int, QString> byIndex = parseNumberedLineMap(out);
    QVector<QString> result(expected);
    bool full = true;
    for (int i = 0; i < expected; ++i) {
        const QHash<int, QString>::const_iterator it = byIndex.constFind(i + 1);
        if (it == byIndex.cend()) {
            full = false; // 有缺行 → 尝试合并行恢复
            break;
        }
        result[i] = it.value();
    }
    if (full)
        return result;
    return splitMergedNumberedLines(stripAnsi(out), expected);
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
