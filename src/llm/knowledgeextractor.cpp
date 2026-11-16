#include "knowledgeextractor.h"

#include "llmutils.h"
#include "settingsdialog.h"

#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

// ===== KnowledgeExtractor 实现 =====
// 材料（总结正文 + 断点标签）按行编号 → 模型回「行号. 知识点 | 别名」→
// 行号映射回出处时间 → 时间反查字幕原文当出处片段。

namespace {

constexpr int kMaxSourceLines = 400;    // 送进提示词的材料行数上限（控上下文）
constexpr int kSnapToleranceMs = 60000; // 时间反查字幕的最大偏差（总结时间是"大致时间"）
constexpr int kMaxPoints = 40;          // 单视频知识点上限：宁缺毋滥，防止整页基础常识
constexpr qint64 kSectionSlackMs = 30000; // 小节起始时间是模型"大致时间"，前后留 30s 找字幕

struct SourceLine
{
    qint64 ms = 0;      // 出处时间（0 = 未知）
    qint64 endMs = 0;   // 所属小节终点（0 = 未知；仅用于限定字幕匹配范围）
    QString text;       // 去掉时间戳后的正文
    bool fromClip = false;
    bool fromCard = false; // 卡片时间本身是精确的，不再用字幕改写
    bool msApprox = false; // 时间继承自小节标题，不是该行自带 → 需要用术语精确对字幕
};

// "H:MM" / "H:MM:SS" → 毫秒
qint64 parseClock(const QString &s)
{
    const QStringList p = s.trimmed().split(QLatin1Char(':'));
    if (p.size() < 2 || p.size() > 3)
        return -1;
    bool ok1 = false, ok2 = false, ok3 = true;
    const int a = p.at(0).toInt(&ok1);
    const int b = p.at(1).toInt(&ok2);
    int c = 0;
    if (p.size() == 3)
        c = p.at(2).toInt(&ok3);
    if (!ok1 || !ok2 || !ok3 || a < 0 || b < 0 || b > 59 || c < 0 || c > 59)
        return -1;
    return (qint64(a) * 3600 + qint64(b) * 60 + c) * 1000;
}

// 小节标题里的时间段：`### [12:34-13:00] 标题` / `【12:34~13:00】`。
// 只要带方括号，避免把正文里的 "1:2" 之类数字误当时间。
bool takeSectionRange(const QString &line, qint64 *startMs, qint64 *endMs)
{
    static const QRegularExpression re(QStringLiteral(
        "(?:\\[|【)\\s*(\\d{1,2}:\\d{2}(?::\\d{2})?)\\s*"
        "(?:[-–—~至]\\s*(\\d{1,2}:\\d{2}(?::\\d{2})?))?\\s*(?:\\]|】)"));
    const QRegularExpressionMatch m = re.match(line);
    if (!m.hasMatch())
        return false;
    const qint64 a = parseClock(m.captured(1));
    if (a < 0)
        return false;
    *startMs = a;
    *endMs = m.captured(2).isEmpty() ? 0 : parseClock(m.captured(2));
    return true;
}

// 找出行内第一个时间戳（[HH:MM:SS] / [MM:SS] / 裸 HH:MM:SS，也支持
// [12:34-13:00] 这样的时间段），返回起点毫秒（无则 -1），并把整段时间戳从文本里
// 抹掉——模型不需要看到时间，时间由行号反查。
qint64 takeTime(QString *line)
{
    static const QRegularExpression re(QStringLiteral(
        "\\[?\\s*(\\d{1,2}):(\\d{2})(?::(\\d{2}))?\\s*"
        "(?:[-–—~至]\\s*\\d{1,2}:\\d{2}(?::\\d{2})?)?\\s*\\]?"));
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

// 正文自带的列表序号：1) / 2、 / 3.（后跟空白）/ (4) / 一、
// 点号形式要求后跟空白，避免误伤 "3.14" 这类数字内容
const QRegularExpression &listMarkerRe()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(?:\\(\\s*\\d{1,2}\\s*\\)"
                       "|\\d{1,2}\\s*[)）、]"
                       "|\\d{1,2}[.．](?=\\s)"
                       "|[一二三四五六七八九十]{1,3}\\s*[、）.．])\\s*"));
    return re;
}

// 纯小节标题行（如「【重点与易错点】」）与分隔线：不是知识点材料，还会顶偏行号
bool isHeaderOnlyLine(const QString &line)
{
    static const QRegularExpression headerRe(QStringLiteral("^【[^】]{1,12}】\\s*$"));
    return headerRe.match(line).hasMatch() || line.startsWith(QStringLiteral("——"));
}

// 把总结正文、知识卡片与断点清单整理成带时间的材料行。
// 总结正文的小节标题（`### [12:34-13:00] 标题`）虽然不进清单，但它的时间要
// 继承给本节要点行——此前标题被整行丢掉，所有总结来源的知识点时间都成了 0，
// 在知识点表和知识文档里显示 00:00、双击跳回片头（时间戳问题的根因）。
QVector<SourceLine> buildSourceLines(const QString &summary,
                                     const QVector<KnowledgeCard> &cards,
                                     const QVector<QPair<qint64, QString>> &clips)
{
    QVector<SourceLine> lines;
    qint64 sectionMs = 0;
    qint64 sectionEndMs = 0;
    const QStringList raw = summary.split(QLatin1Char('\n'));
    for (const QString &r : raw) {
        QString line = r.trimmed();
        // markdown 标题不是知识点，还会顶偏行号（模型按行号回指出处，编号必须干净）；
        // 但标题里的时间段要记下来，供后续没有自带时间的要点行继承。
        if (line.startsWith(QLatin1Char('#'))) {
            qint64 a = 0, b = 0;
            if (takeSectionRange(line, &a, &b)) {
                sectionMs = a;
                sectionEndMs = b;
            } else {
                QString probe = line;
                const qint64 one = takeTime(&probe);
                if (one >= 0) {
                    sectionMs = one;
                    sectionEndMs = 0;
                } else {
                    // 无时间的 `## 重点/复习建议` 等大节：不能继续继承上一节的时间，
                    // 否则跨节条目会集体落到上一节开头。
                    sectionMs = 0;
                    sectionEndMs = 0;
                }
            }
            continue;
        }
        if (line.isEmpty() || isHeaderOnlyLine(line))
            continue;
        const qint64 ownMs = takeTime(&line);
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

        const bool approx = ownMs < 0 && sectionMs > 0;
        const qint64 ms = ownMs >= 0 ? ownMs : (approx ? sectionMs : 0);
        lines << SourceLine{ms, approx ? sectionEndMs : 0, line, false, false, approx};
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
        lines << SourceLine{c.startMs, 0, line, false, true, false};
        if (lines.size() >= kMaxSourceLines)
            return lines;
        const QString dt = c.detail.trimmed();
        if (!dt.isEmpty()) {
            lines << SourceLine{c.startMs, 0, QStringLiteral("%1详解：%2").arg(tag, dt.left(160)),
                                false, true, false};
            if (lines.size() >= kMaxSourceLines)
                return lines;
        }
    }
    for (const auto &c : clips) {
        const QString label = c.second.trimmed();
        if (label.isEmpty())
            continue;
        lines << SourceLine{c.first, 0, QStringLiteral("【断点】%1").arg(label), true, false, false};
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
        "请只提取「本课特有、值得复习和检索的知识点」——老师在课上实际讲解、推导或"
        "使用过的概念、术语、方法、定理、公式、题型。\n"
        "判断标准（宁缺毋滥）：\n"
        "- 必须在本课材料里有定义、解释、推导、操作步骤或例题支撑；只是顺带提到、"
        "没有展开讲的名词不要；\n"
        "- 必须是本课程/学科的专业内容；人人都知道的生活常识、软件操作常识、"
        "泛泛的主题词一律不要；\n"
        "- 反例（不要收）：电脑、手机、视频、时间、学习、老师、课程、内容、"
        "方法、问题、知识、总结、注意事项；\n"
        "- 断点标签只用于定位出处，不要把「第一题」「第二题」「重点讲解」等标签本身"
        "当知识点；\n"
        "- 通用基础概念如果本课没有专门讲解，也不要收；\n"
        "输出规则：\n"
        "1. 每行格式固定为：行号. 知识点名称 | 别名1,别名2\n"
        "   —— 行号必须取自下面清单里真实存在的行号，指出这个知识点出现在哪一行；\n"
        "   —— 别名是同一个东西的其它说法或英文名，没有就留空，但竖线必须保留；\n"
        "2. 知识点名称 2~12 字，是能直接拿去搜索的术语，不要写成一句话或带解释；\n"
        "3. 同一个知识点只列一次，不要换名字重复列；\n"
        "4. 数量克制：一般每 10 分钟 3~8 个，全片最多 40 个；\n"
        "5. 不要解释、不要注释；确实没有合格的知识点就输出：无\n\n"
        "清单：\n%1").arg(body);
}

// 依据时间取附近字幕原文当出处片段（±1 条，供检索命中后回喂模型当证据）
QString snippetNear(const QVector<Subtitle::Cue> &cues, qint64 ms)
{
    if (cues.isEmpty() || ms <= 0)
        return QStringLiteral("");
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
        return QStringLiteral(""); // 时间离字幕太远 → 不硬凑一条错的出处
    QString s = cues.at(best).text;
    if (best + 1 < cues.size() && cues.at(best + 1).start - cues.at(best).end <= 3000)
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
    static const QRegularExpression spacesRe(QStringLiteral("\\s+"));
    // 术语里出现这些标点 = 模型写成了一句话/解释，不是可检索的知识点
    static const QRegularExpression sentencePunctRe(QStringLiteral("[，。！？；\\n]"));
    // 基础常识/课程口语的硬过滤（提示词已要求排除，这里再兜一道，
    // 防止模型把「老师/视频/学习方法」这类词当成知识点写进检索库）
    static const QSet<QString> kGenericTerms {
        QStringLiteral("老师"), QStringLiteral("同学"), QStringLiteral("大家"),
        QStringLiteral("课程"), QStringLiteral("课堂"), QStringLiteral("视频"),
        QStringLiteral("电脑"), QStringLiteral("手机"), QStringLiteral("软件"),
        QStringLiteral("操作"), QStringLiteral("步骤"), QStringLiteral("方法"),
        QStringLiteral("问题"), QStringLiteral("内容"), QStringLiteral("知识"),
        QStringLiteral("笔记"), QStringLiteral("总结"), QStringLiteral("建议"),
        QStringLiteral("注意"), QStringLiteral("重点"), QStringLiteral("难点"),
        QStringLiteral("考点"), QStringLiteral("考试"), QStringLiteral("作业"),
        QStringLiteral("练习"), QStringLiteral("学习"), QStringLiteral("开始"),
        QStringLiteral("结束"), QStringLiteral("介绍"), QStringLiteral("讲解"),
        QStringLiteral("回顾"), QStringLiteral("下一节"), QStringLiteral("本节课"),
        QStringLiteral("这一节"), QStringLiteral("知识点"), QStringLiteral("学习方法"),
        QStringLiteral("操作步骤"), QStringLiteral("注意事项"), QStringLiteral("基础知识"),
        QStringLiteral("生活常识"), QStringLiteral("课程内容")};

    // 术语在字幕里出现（忽略空白，兼容英文术语被 ASR 插空格）
    const auto cueHas = [](const QString &haystack, const QString &needle) {
        if (needle.trimmed().isEmpty())
            return false;
        if (haystack.contains(needle, Qt::CaseInsensitive))
            return true;
        QString h = haystack;
        QString n = needle;
        h.remove(spacesRe);
        n.remove(spacesRe);
        return !n.isEmpty() && h.contains(n, Qt::CaseInsensitive);
    };
    const auto snippetAt = [&cues](int i) {
        if (i < 0 || i >= cues.size())
            return QStringLiteral("");
        QString s = cues.at(i).text;
        if (i + 1 < cues.size() && cues.at(i + 1).start - cues.at(i).end <= 3000)
            s += QLatin1Char(' ') + cues.at(i + 1).text;
        return s;
    };
    // 在 [fromMs, toMs] 内按术语/别名找时间最早的一条字幕（0 = 不限）。
    // 不假设 cues 已排序：实时识别/导入可能让条目顺序与时间顺序不一致。
    const auto findCue = [&cues, &cueHas](const QString &term, const QStringList &aliases,
                                          qint64 fromMs, qint64 toMs) {
        int best = -1;
        qint64 bestStart = 0;
        for (int i = 0; i < cues.size(); ++i) {
            const Subtitle::Cue &c = cues.at(i);
            if (fromMs > 0 && c.start < fromMs)
                continue;
            if (toMs > 0 && c.start > toMs)
                continue;
            bool match = cueHas(c.text, term);
            if (!match) {
                for (const QString &a : aliases) {
                    if (cueHas(c.text, a)) {
                        match = true;
                        break;
                    }
                }
            }
            if (match && (best < 0 || c.start < bestStart)) {
                best = i;
                bestStart = c.start;
            }
        }
        return best;
    };
    const auto cleanTerm = [](QString term) {
        static const QString punct =
            QStringLiteral(" \t，。、；;：:！？!?（）()【】[]<>《》\"'“”‘’*`");
        term = term.trimmed();
        while (!term.isEmpty() && punct.contains(term.at(0)))
            term.remove(0, 1);
        while (!term.isEmpty() && punct.contains(term.at(term.size() - 1)))
            term.chop(1);
        return term.trimmed();
    };
    // 在整片字幕里找离 centerMs 最近的一次术语出现（最多 maxDistanceMs）：
    // 总结行自带时间可能偏几分钟（模型写的是"大致时间"），近邻找不到时用它兜底。
    const auto findClosestCue = [&cues, &cueHas](const QString &term,
                                                 const QStringList &aliases, qint64 centerMs,
                                                 qint64 maxDistanceMs) {
        int best = -1;
        qint64 bestDelta = 0;
        for (int i = 0; i < cues.size(); ++i) {
            const Subtitle::Cue &c = cues.at(i);
            bool match = cueHas(c.text, term);
            if (!match) {
                for (const QString &a : aliases) {
                    if (cueHas(c.text, a)) {
                        match = true;
                        break;
                    }
                }
            }
            if (!match)
                continue;
            const qint64 d = qAbs(c.start - centerMs);
            if (d <= maxDistanceMs && (best < 0 || d < bestDelta)) {
                best = i;
                bestDelta = d;
            }
        }
        return best;
    };
    // 材料行里是否真的出现这个术语/别名（用于纠正模型给错的出处行号）
    const auto lineHasTerm = [&cueHas](const SourceLine &l, const QString &term,
                                       const QStringList &aliases) {
        if (cueHas(l.text, term))
            return true;
        for (const QString &a : aliases)
            if (cueHas(l.text, a))
                return true;
        return false;
    };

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

        term = cleanTerm(term);
        // 过滤：空/未知、整句、过长、基础常识、重复（英文大小写不敏感）
        if (term.isEmpty() || term == QStringLiteral("无") || term.size() > 20
            || sentencePunctRe.match(term).hasMatch() || kGenericTerms.contains(term))
            continue;
        const QString key = term.toCaseFolded();
        if (seen.contains(key))
            continue;
        seen.insert(key);

        KnowledgePoint p;
        p.path = path;
        p.term = term;
        static const QRegularExpression sep(QStringLiteral("[,，、/;；]"));
        const QStringList aliasList = aliasesCsv.split(sep, Qt::SkipEmptyParts);
        for (const QString &a : aliasList) {
            const QString s = cleanTerm(a);
            if (!s.isEmpty() && !p.aliases.contains(s))
                p.aliases << s;
        }

        // 模型偶尔会把行号指错（实测把「多模态融合方式」指到相邻的注意力断点行）：
        // 若它给的出处行里根本没有这个术语，改取"包含该术语且时间最接近"的材料行。
        int useIdx = idx - 1;
        if (!lineHasTerm(lines.at(useIdx), term, p.aliases)) {
            int best = useIdx;
            qint64 bestDelta = 0;
            for (int j = 0; j < lines.size(); ++j) {
                if (j == useIdx || !lineHasTerm(lines.at(j), term, p.aliases))
                    continue;
                // 不为了纠正行号把已知时间换成未知时间
                if (lines.at(j).ms <= 0 && !lines.at(j).fromClip && !lines.at(j).fromCard)
                    continue;
                const qint64 d = qAbs(lines.at(j).ms - lines.at(useIdx).ms);
                if (best == useIdx || d < bestDelta) {
                    best = j;
                    bestDelta = d;
                }
            }
            useIdx = best;
        }
        const SourceLine &src = lines.at(useIdx);

        // 时间戳策略：
        //  · 卡片/断点时间本身精确 → 直接采用；
        //  · 总结行（自带时间或继承小节时间）→ 在时间附近用术语对字幕，钉到真实起点；
        //  · 完全未知 → 全片找术语首次出现。
        // 后两条是本次修复的核心：以前总结来源的时间要么落在小节起点、要么是 00:00。
        QString snippet;
        if (src.fromClip || src.fromCard) {
            p.startMs = src.ms;
            snippet = snippetNear(cues, src.ms);
        } else if (!src.msApprox && src.ms > 0) {
            // 总结行自带时间（模型给的是"大致时间"）：先 ±60s 内找；找不到再放宽到
            // ±5 分钟取最近一次出现（实测总结写 12:10、字幕实际 15:00 的偏差）。
            p.startMs = src.ms;
            snippet = snippetNear(cues, src.ms);
            int hit = findCue(term, p.aliases, qMax<qint64>(0, src.ms - 60000),
                              src.ms + 60000);
            if (hit < 0)
                hit = findClosestCue(term, p.aliases, src.ms, 300000);
            if (hit >= 0) {
                p.startMs = cues.at(hit).start;
                snippet = snippetAt(hit);
            }
        } else {
            const qint64 from = src.ms > 0 ? qMax<qint64>(0, src.ms - kSectionSlackMs) : 0;
            const qint64 to = src.endMs > 0 ? src.endMs + kSectionSlackMs : 0;
            int hit = findCue(term, p.aliases, from, to);
            if (hit < 0 && src.ms <= 0)
                hit = findCue(term, p.aliases, 0, 0); // 完全没时间：全片首次出现
            if (hit >= 0) {
                p.startMs = cues.at(hit).start;
                snippet = snippetAt(hit);
            } else {
                p.startMs = src.ms; // 字幕里找不到该术语：退回小节起点（0 = 未知）
                snippet = snippetNear(cues, src.ms);
            }
        }
        p.snippet = snippet;
        p.source = src.fromClip ? QStringLiteral("clip") : QStringLiteral("summary");
        out << p;
        if (out.size() >= kMaxPoints)
            break; // 数量护栏：宁可少收，不让知识点页变成常识清单
    }
    return out;
}

} // namespace

KnowledgeExtractor::KnowledgeExtractor(QObject *parent)
    : QObject(parent)
{
}

KnowledgeExtractor::~KnowledgeExtractor()
{
    stop();
}

bool KnowledgeExtractor::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void KnowledgeExtractor::stop()
{
    ++m_generation;
    m_busy = false;
    if (m_queueCancel)
        m_queueCancel->store(true); // 撤回还在云端闸里排队的请求（不真实发出）
    if (m_reply) {
        QNetworkReply *r = m_reply;
        m_reply = nullptr;
        LlmUtils::cancelReply(r);
    }
}

void KnowledgeExtractor::extractAsync(const QString &videoPath, const QString &summary,
                                      const QVector<QPair<qint64, QString>> &clips,
                                      const QVector<KnowledgeCard> &cards,
                                      const QVector<Subtitle::Cue> &cues)
{
    if (videoPath.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有知识点抽取在进行"));
        return;
    }
    if (!available()) {
        emit failed(videoPath,
                    QStringLiteral("未配置在线 API Key：请在「设置 → 在线 API」粘贴 Key"));
        return;
    }
    const QVector<SourceLine> lines = buildSourceLines(summary, cards, clips);
    if (lines.isEmpty()) {
        emit failed(videoPath,
                    QStringLiteral("没有可用材料：请先生成内容总结，或为该视频添加断点"));
        return;
    }

    m_busy = true;
    const int gen = ++m_generation;
    m_reply = nullptr;
    m_queueCancel = std::make_shared<std::atomic<bool>>(false); // 本轮排队请求的取消句柄

    emit stateChanged(QStringLiteral("抽取知识点…"));

    LlmUtils::ChatParams params;
    // 预算按"思考模型也能跑"留量（如用户显式换 GLM-4.7 系，其思考会占 token）；
    // 4096 对 40 条「行号. 术语 | 别名」足够；默认 glm-4-flash-250414 非推理则更宽裕。
    params.maxNewTokens = 4096;
    params.queueIfBusy = true; // 云端并发闸：与总结并跑时排队而非连环 429
    params.cancelFlag = m_queueCancel; // stop() 可撤回还在闸里排队的请求
    params.temperature = 0.2;

    QNetworkReply *reply = LlmUtils::postChat(
        buildPrompt(lines), params,
        [this, gen, videoPath, lines, cues](const QString &text) {
            if (gen != m_generation.load())
                return; // 已被 stop() 作废
            m_busy = false;
            const QVector<KnowledgePoint> points = parsePoints(text, lines, cues, videoPath);
            if (points.isEmpty()) {
                emit failed(videoPath, QStringLiteral("未能从总结/断点中提取到知识点"));
                return;
            }
            emit finished(videoPath, points);
        },
        [this, gen, videoPath](const QString &reason) {
            if (gen != m_generation.load())
                return;
            m_busy = false;
            emit failed(videoPath, reason);
        });

    m_reply = reply;
    // reply 由 LlmUtils 在 finished 后 deleteLater；销毁时摘除（判等防误清下一个请求）
    connect(reply, &QObject::destroyed, this, [this, reply]() {
        if (m_reply == reply)
            m_reply = nullptr;
    });
}
