// GENERATED from src/llm/knowledgeextractor.cpp + src/llm/llmutils.cpp — do not edit
#include <QString>
#include <QStringList>
#include <QVector>
#include <QPair>
#include <QSet>
#include <QRegularExpression>

// 替身类型：被测函数只用到这些字段
namespace Subtitle { struct Cue { qint64 start = 0; qint64 end = 0; QString text; QStringList keywords; }; }
struct KnowledgePoint { QString path; QString term; QStringList aliases; qint64 startMs = 0; QString snippet; QString source; };
// 替身：buildSourceLines 的卡片材料入参（只用到这些成员；subTypeName 为简化实现）
struct KnowledgeCard {
    enum Type { Segment = 0, Qa = 1, Breakpoint = 2, Overview = 3 };
    int type = Segment;
    QString subType;
    QString title;
    QString summary;
    QString detail;
    qint64 startMs = 0;
    static QString subTypeName(const QString &s)
    {
        if (s == QLatin1String("keypoint")) return QStringLiteral("重点");
        if (s == QLatin1String("concept")) return QStringLiteral("概念");
        if (s == QLatin1String("formula")) return QStringLiteral("公式");
        if (s == QLatin1String("example")) return QStringLiteral("例题");
        return QStringLiteral("总结");
    }
};

namespace LlmUtils {
QString stripAnsi(const QString &s)
{
    static const QRegularExpression ansiRe(QStringLiteral("\\x1b\\[[0-9;]*m"));
    QString t = s;
    t.remove(ansiRe);
    return t;
}
}

namespace Extracted {
constexpr int kMaxSourceLines = 400;    // 送进提示词的材料行数上限（控上下文）
constexpr int kSnapToleranceMs = 60000; // 时间反查字幕的最大偏差（总结时间是"大致时间"）
struct SourceLine { qint64 ms = 0; QString text; bool fromClip = false; };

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

bool isHeaderOnlyLine(const QString &line)
{
    static const QRegularExpression headerRe(QStringLiteral("^【[^】]{1,12}】\\s*$"));
    return headerRe.match(line).hasMatch() || line.startsWith(QStringLiteral("——"));
}

QVector<SourceLine> buildSourceLines(const QString &summary,
                                     const QVector<KnowledgeCard> &cards,
                                     const QVector<QPair<qint64, QString>> &clips)
{
    QVector<SourceLine> lines;
    const QStringList raw = summary.split(QLatin1Char('\n'));
    for (const QString &r : raw) {
        QString line = r.trimmed();
        // markdown 标题不是知识点，还会顶偏行号（模型按行号回指出处，编号必须干净）
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || isHeaderOnlyLine(line))
            continue;
        const qint64 ms = takeTime(&line);
        line.remove(QStringLiteral("**"));
        line = line.trimmed();
        // 去掉 markdown 列表符号
        while (!line.isEmpty() && QStringLiteral("*-+•").contains(line.at(0)))
            line.remove(0, 1);
        // 去掉正文自带的序号。清单本身已按行编号，两套编号并存时模型会误取正文序号
        // 当行号（真实 API 实测：清单第 3 行「3. 2) 早期做法…」被回成行号 2）
        line.remove(listMarkerRe());
        line = line.trimmed();
        if (line.size() < 2)
            continue;
        lines << SourceLine{ms < 0 ? 0 : ms, line, false};
        if (lines.size() >= kMaxSourceLines)
            return lines;
    }
    // 知识卡片：标题+概括是稳定的术语来源，详解一行提供定义性表述（截断控上下文）
    for (const KnowledgeCard &c : cards) {
        if (c.type != KnowledgeCard::Segment || c.title.trimmed().isEmpty())
            continue;
        const QString tag = QStringLiteral("【卡片·%1】%2")
                                .arg(KnowledgeCard::subTypeName(c.subType), c.title.trimmed());
        QString line = tag;
        const QString sm = c.summary.trimmed();
        if (!sm.isEmpty())
            line += QStringLiteral("：%1").arg(sm.left(150));
        lines << SourceLine{c.startMs, line, false};
        if (lines.size() >= kMaxSourceLines)
            return lines;
        const QString dt = c.detail.trimmed();
        if (!dt.isEmpty()) {
            lines << SourceLine{c.startMs, QStringLiteral("%1详解：%2").arg(tag, dt.left(160)),
                                false};
            if (lines.size() >= kMaxSourceLines)
                return lines;
        }
    }
    for (const auto &c : clips) {
        const QString label = c.second.trimmed();
        if (label.isEmpty())
            continue;
        lines << SourceLine{c.first, QStringLiteral("【断点】%1").arg(label), true};
        if (lines.size() >= kMaxSourceLines)
            break;
    }
    return lines;
}

QString buildPrompt(const QVector<SourceLine> &lines)
{
    QString body;
    body.reserve(lines.size() * 40);
    for (int i = 0; i < lines.size(); ++i)
        body += QStringLiteral("%1. %2\n").arg(i + 1).arg(lines.at(i).text);

    return QStringLiteral(
        "你是课堂视频知识点整理助手。下面是某节课的内容总结、知识卡片与断点清单"
        "（已按行编号）。"
        "请从中提取「可检索的知识点」——老师在课上讲过的概念、术语、方法、定理、题型，"
        "以便日后按词检索到这节课。\n"
        "规则：\n"
        "1. 每行格式固定为：行号. 知识点名称 | 别名1,别名2\n"
        "   —— 行号必须取自下面清单里真实存在的行号，指出这个知识点出现在哪一行；\n"
        "   —— 别名是同一个东西的其它说法或英文名，没有就留空，但竖线必须保留；\n"
        "2. 知识点名称要短（不超过 12 字），是能直接拿去搜索的词，不要写成一句话；\n"
        "3. 只提取有实质内容的，不要「开头」「小结」「过渡」这类空话；\n"
        "4. 同一个知识点只列一次，不要换名字重复列；\n"
        "5. 不要解释、不要注释；确实提取不到就输出：无\n\n"
        "清单：\n%1").arg(body);
}

QString snippetNear(const QVector<Subtitle::Cue> &cues, qint64 ms)
{
    if (cues.isEmpty() || ms <= 0)
        return QString();
    int best = -1;
    qint64 bestDelta = 0;
    for (int i = 0; i < cues.size(); ++i) {
        const qint64 d = qAbs(cues.at(i).start - ms);
        if (best < 0 || d < bestDelta) {
            best = i;
            bestDelta = d;
        }
    }
    if (best < 0 || bestDelta > kSnapToleranceMs)
        return QString(); // 时间离字幕太远 → 不硬凑一条错的出处
    QString s = cues.at(best).text;
    if (best + 1 < cues.size())
        s += QLatin1Char(' ') + cues.at(best + 1).text;
    return s;
}

QVector<KnowledgePoint> parsePoints(const QString &text, const QVector<SourceLine> &lines,
                                    const QVector<Subtitle::Cue> &cues, const QString &path)
{
    static const QRegularExpression withAlias(
        QStringLiteral("^\\s*(\\d+)\\s*[.、:：)）]\\s*([^|｜]+?)\\s*[|｜]\\s*(.*)$"));
    static const QRegularExpression noAlias(
        QStringLiteral("^\\s*(\\d+)\\s*[.、:：)）]\\s*(.+)$"));

    QVector<KnowledgePoint> out;
    QSet<QString> seen;
    const QStringList raw = LlmUtils::stripAnsi(text).split(QLatin1Char('\n'));
    for (const QString &r : raw) {
        const QString line = r.trimmed();
        if (line.isEmpty() || line.startsWith(QStringLiteral("```")))
            continue;

        int idx = -1;
        QString term;
        QString aliasesCsv;
        const QRegularExpressionMatch ma = withAlias.match(line);
        if (ma.hasMatch()) {
            idx = ma.captured(1).toInt();
            term = ma.captured(2).trimmed();
            aliasesCsv = ma.captured(3).trimmed();
        } else {
            const QRegularExpressionMatch mb = noAlias.match(line);
            if (!mb.hasMatch())
                continue; // 解释性文字/客套话，忽略
            idx = mb.captured(1).toInt();
            term = mb.captured(2).trimmed();
        }
        // 行号越界 = 模型编的，丢弃（宁可少收，不收错出处）
        if (idx < 1 || idx > lines.size())
            continue;
        if (term.isEmpty() || term == QStringLiteral("无") || seen.contains(term))
            continue;
        seen.insert(term);

        const SourceLine &src = lines.at(idx - 1);
        KnowledgePoint p;
        p.path = path;
        p.term = term;
        static const QRegularExpression sep(QStringLiteral("[,，、/;；]"));
        const QStringList aliasList = aliasesCsv.split(sep, Qt::SkipEmptyParts);
        for (const QString &a : aliasList) {
            const QString s = a.trimmed();
            if (!s.isEmpty())
                p.aliases << s;
        }
        p.startMs = src.ms;
        p.snippet = snippetNear(cues, src.ms);
        p.source = src.fromClip ? QStringLiteral("clip") : QStringLiteral("summary");
        out << p;
    }
    return out;
}
}
