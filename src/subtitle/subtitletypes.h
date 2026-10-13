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
        // 关键词留空由用户手动标注：自动填词会让"关键词高亮"变成整句变色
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
