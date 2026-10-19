// GENERATED from src/subtitle/textpolisher.cpp — do not edit
#include <QChar>
#include <QString>
#include <QStringList>

static QString applyWidthNormalization(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        const ushort u = c.unicode();
        if (u == 0x3000)
            out += QLatin1Char(' ');
        else if (u >= 0xFF01 && u <= 0xFF5E)
            out += QChar(static_cast<char16_t>(u - 0xFEE0));
        else
            out += c;
    }
    return out;
}

static bool isFillerSpan(const QString &span)
{
    static const QStringList tokens = {QStringLiteral("就是说"), QStringLiteral("那个"),
                                       QStringLiteral("这个"), QStringLiteral("然后"),
                                       QStringLiteral("对吧"), QStringLiteral("是吧")};
    static const QString interj = QStringLiteral("嗯呃哎唉哦噢喔啊呀嘛");
    static const QString punct =
        QStringLiteral("，。！？；：、…,.!?;: \t　");
    int p = 0;
    while (p < span.size()) {
        bool matched = false;
        for (const QString &t : tokens) {
            if (span.mid(p).startsWith(t)) {
                p += t.size();
                matched = true;
                break;
            }
        }
        if (matched)
            continue;
        if (interj.contains(span.at(p))) {
            while (p < span.size() && interj.contains(span.at(p)))
                ++p;
            continue;
        }
        if (punct.contains(span.at(p))) {
            while (p < span.size() && punct.contains(span.at(p)))
                ++p;
            continue;
        }
        return false;
    }
    return true;
}

static bool isFillerRemovalOnly(const QString &orig, const QString &corr)
{
    if (corr.isEmpty() || orig.size() <= corr.size())
        return false; // 必须是纯删除且不能删空
    int i = 0, j = 0;
    bool any = false;
    while (i < orig.size() && j < corr.size()) {
        if (orig.at(i) == corr.at(j)) {
            ++i;
            ++j;
            continue;
        }
        // 收集本段被删除的字符，直到与 corr 重新对齐
        const int delStart = i;
        while (i < orig.size() && orig.at(i) != corr.at(j))
            ++i;
        if (i - delStart > 12 || !isFillerSpan(orig.mid(delStart, i - delStart)))
            return false;
        any = true;
    }
    if (i < orig.size()) { // 尾部剩余同样必须是白名单片段
        if (!isFillerSpan(orig.mid(i)))
            return false;
        any = true;
    }
    return any && j == corr.size();
}
