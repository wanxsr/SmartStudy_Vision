// ===== 字幕公共类型：Subtitle::Cue 结构、毫秒 <-> SRT 时间戳转换与 .srt 文件解析/生成。
#ifndef SUBTITLETYPES_H
#define SUBTITLETYPES_H

#include <QByteArray>
#include <QColor>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

namespace Subtitle {

// 一条字幕：时间轴毫秒 + 文本 + 关键词
struct Cue
{
    qint64 start = 0;
    qint64 end = 0;
    QString text;
    QStringList keywords;

    bool isValid() const { return start >= 0 && end > start && !text.trimmed().isEmpty(); }
};

// 毫秒 <-> SRT 时间（HH:MM:SS,mmm）
inline QString msToSrtTime(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const qint64 total = ms;
    const int h = static_cast<int>(total / 3600000);
    const int m = static_cast<int>((total % 3600000) / 60000);
    const int s = static_cast<int>((total % 60000) / 1000);
    const int mil = static_cast<int>(total % 1000);
    return QStringLiteral("%1:%2:%3,%4")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'))
        .arg(mil, 3, 10, QLatin1Char('0'));
}

inline qint64 srtTimeToMs(const QString &s)
{
    const QRegularExpression re(QStringLiteral("(\\d+):(\\d+):(\\d+)[,.]?(\\d*)"));
    const QRegularExpressionMatch m = re.match(s.trimmed());
    if (!m.hasMatch())
        return -1;
    const int h = m.captured(1).toInt();
    const int mi = m.captured(2).toInt();
    const int se = m.captured(3).toInt();
    const QString msPart = m.captured(4);
    const int mil = msPart.isEmpty() ? 0 : msPart.leftJustified(3, QLatin1Char('0')).toInt();
    return h * 3600000LL + mi * 60000LL + se * 1000LL + mil;
}

// 简单关键词启发式：拉丁词长度>=3 / 数字段；供文本被编辑后刷新用。
inline QStringList extractKeywords(const QString &text)
{
    QStringList out;
    static const QRegularExpression tokenRe(QStringLiteral("[\\p{L}\\p{N}_]{2,}"));
    auto it = tokenRe.globalMatch(text);
    while (it.hasNext()) {
        const QString tok = it.next().captured(0);
        if (out.contains(tok) || tok.size() > 40)
            continue;
        out << tok;
    }
    return out.mid(0, 4);
}

// 用关键词高亮把字幕文本渲染成富文本。
// 透明背景：高亮只改文字前景色(不加底色，避免整句糊成色块)。
// 关键词几乎占满整句(如中文整句被当作一个词)时不着色，避免整行变色。
inline QString cueToHtml(const Cue &cue, const QColor &hlColor, bool highlightOn)
{
    QString html = cue.text.toHtmlEscaped();
    if (highlightOn && !cue.keywords.isEmpty()) {
        const int total = cue.text.size();
        for (const QString &kw : cue.keywords) {
            if (kw.size() * 2 >= total)
                continue;
            const QString esc = kw.toHtmlEscaped();
            html.replace(esc,
                         QStringLiteral("<span style=\"color:%1;\">%2</span>")
                             .arg(hlColor.name(), esc));
        }
    }
    return html;
}

inline QVector<Cue> parseSrt(const QByteArray &data)
{
    QVector<Cue> cues;
    QString text = QString::fromUtf8(data);
    if (!text.isEmpty() && text.at(0) == QChar(0xFEFF))
        text.remove(0, 1);
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));

    const QStringList blocks = text.split(QLatin1String("\n\n"), Qt::SkipEmptyParts);
    static const QRegularExpression timeRe(
        QStringLiteral("(\\d+):(\\d+):(\\d+)[,.]?(\\d*)\\s*-->\\s*(\\d+):(\\d+):(\\d+)[,.]?(\\d*)"));
    for (const QString &block : blocks) {
        const QStringList lines = block.split(QLatin1Char('\n'));
        int idx = 0;
        // 跳过序号行
        if (!lines.isEmpty() && lines.first().trimmed().toInt() > 0)
            idx = 1;
        if (idx >= lines.size())
            continue;
        const QRegularExpressionMatch m = timeRe.match(lines.at(idx));
        if (!m.hasMatch())
            continue;
        Cue cue;
        cue.start = srtTimeToMs(QStringLiteral("%1:%2:%3,%4")
                                    .arg(m.captured(1), m.captured(2), m.captured(3), m.captured(4)));
        cue.end = srtTimeToMs(QStringLiteral("%1:%2:%3,%4")
                                  .arg(m.captured(5), m.captured(6), m.captured(7), m.captured(8)));
        QStringList body;
        for (int i = idx + 1; i < lines.size(); ++i) {
            if (lines.at(i).isEmpty())
                continue;
            body << lines.at(i);
        }
        cue.text = body.join(QLatin1Char(' ')).trimmed();
        cue.keywords = extractKeywords(cue.text);
        if (cue.isValid())
            cues << cue;
    }
    return cues;
}

inline QByteArray toSrt(const QVector<Cue> &cues)
{
    QString out;
    for (int i = 0; i < cues.size(); ++i) {
        const Cue &c = cues.at(i);
        out += QStringLiteral("%1\n%2 --> %3\n%4\n\n")
                   .arg(i + 1)
                   .arg(msToSrtTime(c.start), msToSrtTime(c.end), c.text);
    }
    return out.toUtf8();
}

} // namespace Subtitle

#endif // SUBTITLETYPES_H
