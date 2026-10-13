// GENERATED from src/llm/qaagent.cpp — do not edit
#include "subtitletypes.h"
#include <QChar>
#include <QPair>
#include <QRegularExpression>
#include <QString>
#include <QVector>
#include <algorithm>
#include <QtGlobal>

namespace QaExtract {
QVector<QString> splitTranscriptChunks(const QVector<Subtitle::Cue> &cues, int budget);
QVector<QPair<qint64, QString>> parseTimedItems(const QString &text);
QString mergeTimedItems(const QVector<QString> &outputs);
}
namespace QaScan {
QVector<qint64> sampleTimestamps(qint64 horizonMs, int maxFrames, qint64 minIntervalMs);
}

QString qaHms(qint64 totalSeconds)
{
    const qint64 h = totalSeconds / 3600;
    const qint64 m = (totalSeconds % 3600) / 60;
    const qint64 s = totalSeconds % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QChar('0'));
}
const QRegularExpression &timedLineRegex()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(?:\\d{1,3}[.、)）]\\s*)?[\\[\\【]\\s*(\\d{1,2}):(\\d{1,2})(?::(\\d{1,2}))?\\s*[\\]\\】]\\s*(.*)$"));
    return re;
}
QString normalizeItemText(const QString &text)
{
    QString out;
    for (const QChar &c : text) {
        if (c.isLetterOrNumber())
            out += c;
    }
    return out.toLower();
}

QVector<QString> QaExtract::splitTranscriptChunks(const QVector<Subtitle::Cue> &cues, int budget)
{
    QVector<QString> chunks;
    if (cues.isEmpty() || budget <= 0)
        return chunks;
    QString cur;
    for (const Subtitle::Cue &c : cues) {
        const QString line = QStringLiteral("[%1] %2\n").arg(qaHms(c.start / 1000), c.text);
        if (!cur.isEmpty() && cur.size() + line.size() > budget) {
            chunks << cur;
            cur.clear();
        }
        cur += line; // 单句超预算也随当前段收尾后自成一段（劈开句子比超预算更糟）
    }
    if (!cur.isEmpty())
        chunks << cur;
    return chunks;
}
QVector<QPair<qint64, QString>> QaExtract::parseTimedItems(const QString &text)
{
    QVector<QPair<qint64, QString>> items;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const auto m = timedLineRegex().match(line);
        if (!m.hasMatch())
            continue; // 无时间戳的行（说明文/编号噪音）不是条目
        const qint64 part1 = m.captured(1).toLongLong();
        const qint64 part2 = m.captured(2).toLongLong();
        const bool hasHours = !m.captured(3).isEmpty(); // 三段式才是 时:分:秒；两段式是 分:秒
        const qint64 ms = hasHours ? (part1 * 3600000 + part2 * 60000
                                      + m.captured(3).toLongLong() * 1000)
                                   : (part1 * 60000 + part2 * 1000);
        const QString body = m.captured(4).trimmed();
        if (body.isEmpty())
            continue;
        items.append({ ms, body });
    }
    return items;
}
QString QaExtract::mergeTimedItems(const QVector<QString> &outputs)
{
    QVector<QPair<qint64, QString>> items;
    for (const QString &out : outputs) {
        const auto part = parseTimedItems(out);
        for (const auto &it : part)
            items.append(it);
    }
    if (items.isEmpty()) {
        // 全无条目：模型的"材料不足"等说明要能到达用户，回传第一份非空原文。
        // 「（本段无）」是分段提示词的占位符不是内容——全被它占满时返回空，
        // 让调用方走"提炼没有产出内容"的明确报错，而不是把占位符当答案。
        for (const QString &out : outputs) {
            const QString t = out.trimmed();
            if (!t.isEmpty() && t != QStringLiteral("（本段无）"))
                return t;
        }
        return QString();
    }
    std::stable_sort(items.begin(), items.end(),
                     [](const QPair<qint64, QString> &a, const QPair<qint64, QString> &b) {
                         return a.first < b.first;
                     });
    // 同文去重（全片范围，保留最早一条）：提炼清单里同一条目出现多次从不是用户要的。
    // 典型来源是常驻板书——标题挂在画面上几分钟，每张采样帧都会被视觉批次报告一次，
    // ±5s 窗口挡不住 20s+ 的间隔（实测"规则物体质心"重复 5 次）。时间取首次出现，
    // 字幕与画面批次对同一处内容的重复报道也一并被收敛。
    QVector<QPair<qint64, QString>> accepted;
    QSet<QString> seenNorms;
    for (const auto &it : items) { // items 已按时间稳定排序：先到先留
        const QString norm = normalizeItemText(it.second);
        if (norm.isEmpty())
            continue; // 纯符号/空文本条目不进清单
        if (!seenNorms.contains(norm)) {
            seenNorms.insert(norm);
            accepted.append(it);
        }
    }
    QString out;
    for (const auto &it : accepted)
        out += QStringLiteral("[%1] %2\n").arg(qaHms(it.first / 1000), it.second);
    return out.trimmed();
}
QVector<qint64> QaScan::sampleTimestamps(qint64 horizonMs, int maxFrames, qint64 minIntervalMs)
{
    QVector<qint64> stamps;
    if (horizonMs <= 0 || maxFrames <= 0 || minIntervalMs <= 0)
        return stamps;
    const qint64 interval = qMax(minIntervalMs, (horizonMs + maxFrames - 1) / maxFrames);
    const int count = static_cast<int>(qMin<qint64>(maxFrames, horizonMs / interval));
    stamps.reserve(count);
    for (int i = 0; i < count; ++i)
        stamps.append(interval / 2 + qint64(i) * interval); // 每窗中点：避开片段切换边界
    return stamps;
}
