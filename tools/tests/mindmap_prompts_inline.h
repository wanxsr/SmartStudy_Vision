// GENERATED from src/llm/mindmapgenerator.cpp — do not edit
#include <QString>
#include <QStringList>
#include <QVector>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace MindMapProbe {
qint64 takeTime(QString *line)
{
    static const QRegularExpression re(
        QStringLiteral("\\[?(\\d{1,2}):(\\d{2})(?::(\\d{2}))?\\]?"));
    const QRegularExpressionMatch m = re.match(*line);
    if (!m.hasMatch())
        return -1;
    const int a = m.captured(1).toInt();
    const int b = m.captured(2).toInt();
    const bool hasSec = !m.captured(3).isEmpty();
    const qint64 ms = hasSec ? (qint64(a) * 3600 + qint64(b) * 60 + m.captured(3).toInt()) * 1000
                             : (qint64(a) * 60 + b) * 1000;
    line->remove(m.capturedStart(), m.capturedLength());
    return ms;
}

const QRegularExpression &listMarkerRe()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(?:\\(\\s*\\d{1,2}\\s*\\)"
                       "|\\d{1,2}\\s*[)）、]"
                       "|\\d{1,2}[.．](?=\\s)"
                       "|[一二三四五六七八九十]{1,3}\\s*[、）.．])\\s*"));
    return re;
}

} // namespace MindMapProbe
