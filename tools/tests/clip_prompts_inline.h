// GENERATED from src/llm/clipfinder.cpp — do not edit
#include "subtitletypes.h"
#include <QString>
#include <QVector>
#include <algorithm>

namespace ClipPrompts {
constexpr int kChunkChars = 6000;      // 单段提示词里字幕正文的字数预算
constexpr int kMinTarget = 4;          // 目标断点数的下/上限（按全片时长推算）
constexpr int kMaxTarget = 24;
constexpr int kMinPerChunk = 2;        // 单段至少要求的断点数
constexpr qint64 kNearDuplicateMs = 18000; // 跨段合并：18s 内视为同一处断点

QString hms(qint64 ms)
{
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

QString cleanLabel(const QString &raw)
{
    QString s = raw.trimmed();
    static const QRegularExpression prefix(
        QStringLiteral("^(?:标签|断点|名称|主题)\\s*[：:、.]\\s*"));
    s.remove(prefix);
    // 去掉整体包裹的引号/书名号
    static const QRegularExpression wrap(
        QStringLiteral("^[「『\"'《]\\s*(.+?)\\s*[」』\"'》]$"));
    const QRegularExpressionMatch m = wrap.match(s);
    if (m.hasMatch())
        s = m.captured(1).trimmed();
    return s;
}

int targetCount(qint64 durationMs)
{
    const qint64 minutes = durationMs > 0 ? durationMs / 60000 : 0;
    const int byDuration = static_cast<int>(minutes / 3) + 1;
    return qBound(kMinTarget, byDuration, kMaxTarget);
}

QVector<QPair<qint64, QString>> thinTo(const QVector<QPair<qint64, QString>> &list, int maxCount)
{
    if (maxCount <= 0 || list.size() <= maxCount)
        return list;
    const int n = list.size();
    QVector<QPair<qint64, QString>> out;
    out.reserve(maxCount);
    for (int i = 0; i < maxCount; ++i) {
        const int idx = (maxCount == 1) ? 0 : (i * (n - 1)) / (maxCount - 1);
        out << list.at(idx);
    }
    return out;
}

QString buildFindPrompt(const QVector<Subtitle::Cue> &cues, int base, int count,
                        const QString &guidance, int maxOut)
{
    QString p = QStringLiteral(
        "你是课堂视频断点助手。下面是按时间排列的视频字幕（每行带时间）。"
        "请从中找出每一个「题目 / 知识点 / 章节」的起始位置，作为可跳转的断点。\n"
        "规则：\n"
        "1. 只输出断点，每行格式固定为：行号. 断点标签；\n"
        "2. 标签短而准确，能一眼看出这个断点是什么（如「第一题」「栈的定义」「递归三要素」），"
        "整行不超过 20 字；\n"
        "3. 同一题/同一知识点只标起始行一次，不要拆碎；\n"
        "4. 断点是复习路标而非逐句标注：本段最多输出 %1 个，宁少勿滥；\n"
        "5. 禁止解释、括号注释、复述句子；确实没有明显断点就输出：无\n\n")
                    .arg(maxOut);
    if (!guidance.trimmed().isEmpty())
        p += QStringLiteral("用户特别关注的内容：%1\n只在与这些内容相关的段落起始处标断点。\n\n")
                 .arg(guidance.trimmed());
    p += QStringLiteral("字幕：\n");
    for (int i = 0; i < count; ++i) {
        const int idx = base + i;
        p += QStringLiteral("%1. [%2] %3\n")
                 .arg(idx + 1)
                 .arg(hms(cues.at(idx).start), cues.at(idx).text);
    }
    return p;
}

QString buildLabelPrompt(const QVector<Subtitle::Cue> &cues,
                         const QVector<int> &indices)
{
    QString p = QStringLiteral(
        "你是课堂视频断点助手。下面是若干断点位置及其上下文（每处给出该处字幕与前后各两句）。\n"
        "请给每处断点起一个短标签，能一眼看出这一段在讲什么（如「栈的定义」「递归三要素」「第一题」）。\n"
        "规则：\n"
        "1. 每行格式固定为：序号. 标签；\n"
        "2. 标签不超过 20 字，直接写内容本身，不要复述整句、不要加解释或括号注释，"
        "也不要写「标签：」这类前缀；\n"
        "3. 序号必须与下面给出的一致，一处一行。\n\n");
    for (int i = 0; i < indices.size(); ++i) {
        const int at = indices.at(i);
        QString ctx;
        for (int j = qMax(0, at - 2); j <= qMin(cues.size() - 1, at + 2); ++j) {
            if (j == at)
                ctx += QStringLiteral("【%1】").arg(cues.at(j).text);
            else
                ctx += cues.at(j).text;
            ctx += QLatin1Char(' ');
        }
        p += QStringLiteral("%1. [%2] %3\n").arg(i + 1).arg(hms(cues.at(at).start), ctx.trimmed());
    }
    return p;
}
}
