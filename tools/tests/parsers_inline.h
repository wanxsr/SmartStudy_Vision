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
    // 部分采纳语义（2026-10-16）：1.5B 模型对长块有三种合规失败——合并行（恢复解析
    // 可修）、截断（max_tokens 兜底）、**主动省略行**（实测 30 行块跳过 10 行"冗余"
    // 内容，显式禁令也拦不住）。全有全无会让整块校对白跑，改为：找到的行照常返回、
    // 缺失行留空串（TextPolisher 对空串按"不改"处理，该行保留原文——逐行仍有编辑
    // 距离护栏兜底）。全部行都找不到（空输出/完全乱码）才返回空列表=整批失败。
    const QHash<int, QString> byIndex = parseNumberedLineMap(out);
    QVector<QString> result(expected);
    int found = 0;
    for (int i = 0; i < expected; ++i) {
        const QHash<int, QString>::const_iterator it = byIndex.constFind(i + 1);
        if (it != byIndex.cend()) {
            result[i] = it.value();
            ++found;
        }
    }
    if (found == expected)
        return result; // 全齐：严格路径
    // 缺行 → 合并行恢复：恢复链要求 1..N 完整闭合（全局约束强），成功时**整体采用**——
    // 严格路径的行首匹配在无换行长行里只会命中第 1 行的整段文本，须整体让位
    const QVector<QString> recovered = splitMergedNumberedLines(stripAnsi(out), expected);
    if (!recovered.isEmpty())
        return recovered;
    // 恢复失败 → 严格路径部分采纳：找到的行照常修正，缺失行留空（保留原文）。
    // 但**行内还嵌着行号标记**的严格行不可信——无换行长行里行首锚定会把后续行
    // 并进第 1 行（实测 "1. 甲乙丙丁3. 戊己庚辛" 吞成一行），整行丢弃保原文。
    // 分隔符后紧跟数字的不算（3.14、12:30、25.3 这类数值是正文，不是行号）
    static const QRegularExpression inlineMarker(
        QStringLiteral("\\d\\s*[.、:：)）](?!\\s*\\d)"));
    for (int i = 0; i < expected; ++i)
        if (!result[i].isEmpty() && inlineMarker.match(result[i]).hasMatch())
            result[i].clear();
    return found > 0 ? result : QVector<QString>(); // 一行都没找到=整批失败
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
