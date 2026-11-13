// ===== 字幕公共类型：Subtitle::Cue 结构、毫秒 <-> SRT 时间戳转换与 .srt 文件解析/生成。
#ifndef SUBTITLETYPES_H
#define SUBTITLETYPES_H

#include <QByteArray>
#include <QColor>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace Subtitle {

// 一条字幕：时间轴毫秒 + 文本 + 译文（双语第二行）+ 关键词
struct Cue
{
    qint64 start = 0;
    qint64 end = 0;
    QString text;
    QString translation; // 译文（2026-11-13 自子项目移植双语功能；空 = 无译文/单语）
    QStringList keywords;

    bool isValid() const { return start >= 0 && end > start && !text.trimmed().isEmpty(); }
};

// 句尾“开放字”：这些字几乎不会是句子/短语的收尾（多为连词、介词、副词的前半），
// 切条若停在这里基本是把词劈开了（“等于”切成“等|于”）。供识别切条与校对合并
// 做“回接”判定——前条以此类字收尾时并回下一条（防劈词断句，2026-10-19 用户反馈）
inline bool endsWithOpenClassChar(const QString &text)
{
    static const QString chars =
        QStringLiteral("等在和与把被将使从到对向让给或及而则所以因由至之其该各每另就可最更很");
    return !text.isEmpty() && chars.contains(text.right(1));
}

// ---- 窗口边界劈句修复 ----
// 识别切片多带 2s 尾部语境：跨界句已在前窗完整转写；本窗从句中起切，会把重叠段
// 再转写一遍 → 本窗首条 cue 成了同一句话的重复碎片（3~8 字，约八成窗口边界出现）。
// 判定 prev（本窗前最后一条）与 first（本窗首条）是否同一句话：
//   · 时间上 prev 跨过 first 的起点（连续语音，prev.end 明显晚于 first.start）；
//   · 文本存在 ≥2 字的“prev 后缀 == first 前缀”重叠（同段音频两次转写的同文段）。
// 命中 → 返回去掉重叠后的合并 cue（时间取并集、关键词并集）；否则 nullopt（保持原样）。
// 文本必须精确匹配才合并：任何一边被用户编辑过导致对不上，就退回现状（宁可重复不误并）。
inline std::optional<Cue> mergeBoundaryCues(const Cue &prev, const Cue &first)
{
    if (prev.start >= first.start)
        return std::nullopt; // prev 须确在本窗之前
    // prev.end 带 0.8s 起步的读秒垫尾（末 token+0.8+0.04*字数）：短停顿的真实口语
    // 重复（“第一小题…(0.4s)…第一小题很重要”）的 prev.end 也会盖过 first.start，
    // 阈值须高于垫尾量级——只有明显越过垫尾（重叠段音频确有几百 ms）才算跨界重复
    // 转写，否则会把用户真实重复说的话删掉
    if (prev.end <= first.start + 900)
        return std::nullopt;
    const QString &a = prev.text;
    const QString &b = first.text;
    if (a.isEmpty() || b.isEmpty())
        return std::nullopt;
    int overlap = -1;
    const int kMax = qMin(a.size(), b.size());
    for (int k = kMax; k >= 2; --k) {
        if (a.right(k) == b.left(k)) {
            overlap = k;
            break;
        }
    }
    if (overlap < 0)
        return std::nullopt;
    Cue merged = prev;
    merged.text = a + b.mid(overlap);
    merged.end = qMax(prev.end, first.end);
    for (const QString &kw : first.keywords)
        if (!merged.keywords.contains(kw))
            merged.keywords << kw;
    return merged;
}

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
        // 双语：有译文时正文两行（原声行 + 译文行，SRT 原生多行）——子项目同款合并口径
        QString body = c.text;
        if (!c.translation.trimmed().isEmpty())
            body += QLatin1Char('\n') + c.translation.trimmed();
        out += QStringLiteral("%1\n%2 --> %3\n%4\n\n")
                   .arg(i + 1)
                   .arg(msToSrtTime(c.start), msToSrtTime(c.end), body);
    }
    return out.toUtf8();
}

} // namespace Subtitle

#endif // SUBTITLETYPES_H
