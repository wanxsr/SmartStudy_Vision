// GENERATED from src/player/videoPlayerWidget.cpp — do not edit
#include <QColor>
#include <QString>
#include <QStringList>
#include <QVector>
#include <algorithm>

inline QString markKeywords(const QString &escaped, const QStringList &keywords,
                            const QColor &color)
{
    struct Hit
    {
        int pos = 0;
        int len = 0;
    };
    QVector<Hit> hits;
    for (const QString &kw : keywords) {
        if (kw.isEmpty())
            continue;
        const QString needle = kw.toHtmlEscaped();
        const int len = static_cast<int>(needle.size());
        int from = 0;
        while (true) {
            // 大小写不敏感便于英文关键词命中（中文无影响）
            const int at = escaped.indexOf(needle, from, Qt::CaseInsensitive);
            if (at < 0)
                break;
            hits.append({at, len});
            from = at + len;
        }
    }
    if (hits.isEmpty())
        return escaped;
    // 长词优先、按位置排序；重叠（如同时标了"二叉"和"二叉树"）只取先到的那段
    std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) {
        return a.pos != b.pos ? a.pos < b.pos : a.len > b.len;
    });
    QString out;
    int cursor = 0;
    for (const Hit &h : hits) {
        if (h.pos < cursor)
            continue;
        out += escaped.mid(cursor, h.pos - cursor);
        out += QStringLiteral("<span style=\"color:%1;\">%2</span>")
                   .arg(color.name(), escaped.mid(h.pos, h.len));
        cursor = h.pos + h.len;
    }
    out += escaped.mid(cursor);
    return out;
}
