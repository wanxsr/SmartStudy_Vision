#include "pdfaligner.h"

#include <QRegularExpression>
#include <algorithm>

namespace {

// 标点/空白（粗切）——与 qaagent.cpp 的 termSepRegex 同口径
const QRegularExpression &sepRegex()
{
    static const QRegularExpression sep(
        QStringLiteral("[\\s，。？！、：；,.?!:;()（）\\[\\]【】\"'…·—]+"));
    return sep;
}

// 中文功能词表（二次切分）——与 qaagent.cpp 的 termStopRegex 同口径
const QRegularExpression &stopRegex()
{
    static const QRegularExpression stop(
        QStringLiteral("(为什么|怎么样|是不是|有没有|什么|怎么|怎样|如何|为啥|哪些|哪个|"
                       "哪里|多少|这个|那个|这些|那些|这里|这段|现在|当前|刚才|"
                       "介绍|解释|说明|总结|比较|对比|举例|讲解|讲讲|说说|告诉|了解|"
                       "学习|实现|编写|复习|回顾|请问|帮我|一下|还是|以及|或者|关于|"
                       "对于|还有|老师|视频|课件|课程|第|页|"
                       "的|了|是|吗|呢|吧|啊|嘛|哦|和|与|跟|或|及|对|请|讲|说|看|写|"
                       "教|这|那|都|也|再|又|才|就|要|会|能)"));
    return stop;
}

// 纯 ASCII 词（字母/数字/连字符）
bool isAsciiWord(const QString &t)
{
    if (t.isEmpty())
        return false;
    for (const QChar c : t) {
        const ushort u = c.unicode();
        const bool ok = (u < 128 && c.isLetterOrNumber()) || c == QLatin1Char('-');
        if (!ok)
            return false;
    }
    return true;
}

// 含 CJK 汉字（讲义以中文为主；日文假名/谚文等其它文字同样按原样保留）
bool hasCjk(const QString &t)
{
    for (const QChar c : t) {
        const ushort u = c.unicode();
        if (u >= 0x2E80) // CJK 部首起，覆盖汉字/假名/谚文主要区段
            return true;
    }
    return false;
}

} // namespace

namespace PdfAlign {

QStringList splitMatchTerms(const QString &text)
{
    QStringList out;
    const auto push = [&out](const QString &s) {
        const QString t = s.trimmed();
        if (t.size() < 2)
            return; // 单字噪声多（"的/了"已切，剩单字内容词在页匹配里易误配）
        if (isAsciiWord(t)) {
            const QString low = t.toLower();
            if (!out.contains(low))
                out << low;
        } else if (hasCjk(t)) {
            if (!out.contains(t))
                out << t;
        }
        // 其它（纯符号/空白）丢弃
    };
    for (const QString &part : text.split(sepRegex(), Qt::SkipEmptyParts))
        for (const QString &frag : part.split(stopRegex(), Qt::SkipEmptyParts))
            push(frag);
    return out;
}

int termHitCount(const QString &text, const QStringList &terms)
{
    int hits = 0;
    for (const QString &t : terms) {
        if (t.isEmpty())
            continue;
        if (isAsciiWord(t)) {
            // ASCII 词走词边界匹配：避免 "cat" 子串误中 "concatenate" 这类论文检索噪声
            const QRegularExpression re(
                QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(t)),
                QRegularExpression::CaseInsensitiveOption);
            if (re.match(text).hasMatch())
                ++hits;
        } else if (text.contains(t, Qt::CaseInsensitive)) {
            ++hits;
        }
    }
    return hits;
}

PageTermIndex buildIndex(const QVector<QPair<int, QString>> &pages)
{
    PageTermIndex idx;
    idx.pages.reserve(pages.size());
    for (const auto &p : pages) {
        // QSet::fromList 已在 Qt 6.8 移除：用范围构造（同语义）
        const QStringList terms = splitMatchTerms(p.second);
        idx.pages.append({ p.first, QSet<QString>(terms.cbegin(), terms.cend()) });
    }
    return idx;
}

int matchPage(const QString &frameText, const PageTermIndex &index, int minScore)
{
    const QStringList frameTerms = splitMatchTerms(frameText);
    if (frameTerms.isEmpty())
        return 0;
    int bestPage = 0;
    int bestScore = 0;
    // pages 按页号升序构建：并列时保持更早页（先到先得）
    for (const auto &p : index.pages) {
        int score = 0;
        for (const QString &t : frameTerms)
            if (p.second.contains(t))
                ++score;
        if (score > bestScore) {
            bestScore = score;
            bestPage = p.first;
        }
    }
    return bestScore >= minScore ? bestPage : 0;
}

QVector<PdfAlignRange> mergeRanges(const QVector<QPair<qint64, int>> &hits, qint64 maxGapMs,
                                   qint64 tailMs)
{
    // 过滤无效命中并按时间排序（调用方通常已有序，这里兜底保证）
    QVector<QPair<qint64, int>> pts;
    pts.reserve(hits.size());
    for (const auto &h : hits)
        if (h.second > 0)
            pts.append(h);
    std::sort(pts.begin(), pts.end(),
              [](const QPair<qint64, int> &a, const QPair<qint64, int> &b) {
                  return a.first < b.first;
              });

    QVector<PdfAlignRange> out;
    for (const auto &h : pts) {
        if (!out.isEmpty() && out.last().page == h.second
            && h.first - out.last().endMs <= maxGapMs) {
            out.last().endMs = h.first; // 同页且间隔近：并入当前区间
        } else {
            PdfAlignRange r;
            r.startMs = h.first;
            r.endMs = h.first;
            r.page = h.second;
            out.append(r);
        }
    }
    // 尾延 + 相邻钳制：区间尾给一点余量（最后命中后仍停在该页），但不超过下一段起点
    for (int i = 0; i < out.size(); ++i) {
        out[i].endMs += tailMs;
        if (i + 1 < out.size() && out[i].endMs >= out[i + 1].startMs)
            out[i].endMs = out[i + 1].startMs - 1;
        if (out[i].endMs < out[i].startMs)
            out[i].endMs = out[i].startMs;
    }
    return out;
}

} // namespace PdfAlign
