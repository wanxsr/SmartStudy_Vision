// GENERATED from src/subtitle/textpolisher.cpp — do not edit
#include <QString>
#include <QStringList>
#include <QVector>
#include <QRegularExpression>

#include "../../src/subtitle/subtitletypes.h"

constexpr int kMaxCueChars = 16;

static QString collapseDotRuns(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("[\\.。…]{2,}"));
    QString out = text;
    out.replace(re, QStringLiteral("。"));
    return out;
}

static int visibleLength(const QString &s)
{
    int n = 0;
    for (const QChar c : s)
        if (!c.isSpace())
            ++n;
    return n;
}

static QString stripSentencePunct(const QString &s)
{
    static const QString marks = QStringLiteral("，。！？；：、…,.!?;:");
    QString t = s;
    while (!t.isEmpty() && marks.contains(t.right(1)))
        t.chop(1);
    return t.trimmed();
}

static QString stripSentencePunctAll(const QString &text)
{
    static const QString cjkMarks = QStringLiteral("，。！？；：、…");
    const QString src = collapseDotRuns(text);
    QString out;
    for (int i = 0; i < src.size(); ++i) {
        const QChar c = src.at(i);
        bool drop = cjkMarks.contains(c);
        if (!drop && (c == QLatin1Char(',') || c == QLatin1Char('!')
                      || c == QLatin1Char('?') || c == QLatin1Char(';')))
            drop = true;
        if (!drop && c == QLatin1Char('.')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace())
            && (i == 0 || !src.at(i - 1).isDigit()))
            drop = true;
        if (!drop && c == QLatin1Char(':')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace()))
            drop = true;
        if (!drop)
            out += c;
    }
    return out.trimmed();
}

static QStringList splitAtPunctuation(const QString &text)
{
    QStringList out;
    QString cur;
    static const QString cjkMarks = QStringLiteral("，。！？；：、…");
    const QString src = collapseDotRuns(text);
    for (int i = 0; i < src.size(); ++i) {
        const QChar c = src.at(i);
        bool boundary = cjkMarks.contains(c);
        if (!boundary && (c == QLatin1Char(',') || c == QLatin1Char('!')
                          || c == QLatin1Char('?') || c == QLatin1Char(';')))
            boundary = true;
        // 英文句点只在“句末+后接空格/结尾”时断，避免把 3.14 拆成两段；
        // 冒号同理，避免把 12:30 拆开
        if (!boundary && c == QLatin1Char('.')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace())
            && (i == 0 || !src.at(i - 1).isDigit()))
            boundary = true;
        if (!boundary && c == QLatin1Char(':')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace()))
            boundary = true;
        if (boundary) {
            const QString s = stripSentencePunct(cur);
            if (!s.isEmpty())
                out << s;
            cur.clear();
        } else {
            cur += c;
        }
    }
    const QString tail = stripSentencePunct(cur);
    if (!tail.isEmpty())
        out << tail;
    return out;
}

static QStringList splitAtConjunction(const QString &text)
{
    static const QStringList marks = {
        QStringLiteral("所以"), QStringLiteral("因此"), QStringLiteral("但是"),
        QStringLiteral("然后"), QStringLiteral("因为"), QStringLiteral("也就是"),
        QStringLiteral("也就是说"), QStringLiteral("如果"), QStringLiteral("那么"),
        QStringLiteral("不过"), QStringLiteral("其实"), QStringLiteral("例如"),
        QStringLiteral("比如"), QStringLiteral("其中"), QStringLiteral("并且"),
        QStringLiteral("而且"), QStringLiteral("同时"), QStringLiteral("接下来")};
    int best = -1;
    QString bestMark;
    const int mid = text.size() / 2;
    for (const QString &m : marks) {
        int from = 0;
        while (true) {
            const int pos = text.indexOf(m, from);
            if (pos < 0)
                break;
            const int left = visibleLength(text.left(pos));
            const int right = visibleLength(text.mid(pos + m.size()));
            if (left >= 4 && right >= 3
                && (best < 0 || qAbs(pos - mid) < qAbs(best - mid))) {
                best = pos;
                bestMark = m;
            }
            from = pos + m.size();
        }
    }
    if (best <= 0)
        return {text};
    QStringList out;
    out << text.left(best).trimmed();
    out << text.mid(best).trimmed();
    return out;
}

static QVector<Subtitle::Cue> splitCueForDisplay(const Subtitle::Cue &cue)
{
    if (visibleLength(cue.text) <= kMaxCueChars) {
        // 短行不拆条（避免 2~3 字碎条一闪而过），但句读标点同样不进字幕文本；
        // 纯标点文本返回空——finishJob 对空结果回退保留原文（宁可留标点不出空字幕）
        Subtitle::Cue c = cue;
        c.text = stripSentencePunctAll(cue.text);
        return c.text.isEmpty() ? QVector<Subtitle::Cue>()
                                : QVector<Subtitle::Cue>{c};
    }
    QStringList parts;
    for (const QString &seg : splitAtPunctuation(cue.text)) {
        if (visibleLength(seg) <= kMaxCueChars) {
            parts << seg;
            continue;
        }
        // 标点切完仍长：在语义连接词处再拆一次；拆不动就保留
        const QStringList sub = splitAtConjunction(seg);
        if (sub.size() == 2 && !sub.at(0).isEmpty() && !sub.at(1).isEmpty()) {
            parts << sub.at(0);
            // 右半仍超长时递归再拆一轮（避免无限递归）
            if (visibleLength(sub.at(1)) > kMaxCueChars) {
                const QStringList sub2 = splitAtConjunction(sub.at(1));
                if (sub2.size() == 2 && !sub2.at(0).isEmpty() && !sub2.at(1).isEmpty()) {
                    parts << sub2.at(0);
                    parts << sub2.at(1);
                } else {
                    parts << sub.at(1);
                }
            } else {
                parts << sub.at(1);
            }
        } else {
            parts << seg;
        }
    }
    // 去掉空段/碎段（≤2 字并回前一段，避免“x一”“y一”这类碎条一闪而过）
    QStringList merged;
    for (const QString &p : parts) {
        if (p.isEmpty())
            continue;
        if (visibleLength(p) <= 2 && !merged.isEmpty()) {
            merged.last() += p;
        } else {
            merged << p;
        }
    }
    if (merged.size() <= 1) {
        // 走到这里的长行基本无标点；同样过一遍全文去句读保持口径一致
        Subtitle::Cue c = cue;
        c.text = stripSentencePunctAll(cue.text);
        return c.text.isEmpty() ? QVector<Subtitle::Cue>()
                                : QVector<Subtitle::Cue>{c};
    }

    // 按可见字数比例分配时长；每段至少 1ms，保证时间轴严格递增
    const qint64 totalMs = qMax<qint64>(1, cue.end - cue.start);
    QVector<int> weights;
    int sum = 0;
    for (const QString &p : merged) {
        const int w = qMax(1, visibleLength(p));
        weights << w;
        sum += w;
    }
    QVector<Subtitle::Cue> out;
    qint64 used = 0;
    for (int i = 0; i < merged.size(); ++i) {
        Subtitle::Cue c = cue;
        c.text = merged.at(i);
        c.keywords.clear();
        if (i == merged.size() - 1) {
            c.end = cue.end;
        } else {
            used += totalMs * weights.at(i) / sum;
            c.end = cue.start + qMax<qint64>(1, used);
        }
        c.start = (i == 0) ? cue.start : out.last().end;
        if (c.end <= c.start)
            c.end = c.start + 1;
        out << c;
    }
    // 关键词只放到实际包含它的那一段；都不包含则放第一段（保持高亮可编辑）
    for (const QString &kw : cue.keywords) {
        bool placed = false;
        for (Subtitle::Cue &c : out)
            if (c.text.contains(kw, Qt::CaseInsensitive)) {
                c.keywords << kw;
                placed = true;
                break;
            }
        if (!placed && !out.isEmpty())
            out.first().keywords << kw;
    }
    return out;
}
