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

struct SourceLine
{
    qint64 ms = 0;    // 出处时间（0 = 该行没写时间）
    QString text;     // 去掉时间戳后的正文
    bool fromClip = false;
};

// 找出行内第一个时间戳（[HH:MM:SS] / [MM:SS] / 裸 HH:MM:SS），返回毫秒（无则 -1），
// 并把该时间戳从文本里抹掉——模型不需要看到时间，时间由行号反查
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

// 把总结正文、知识卡片与断点清单整理成带时间的材料行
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

// 依据时间取附近字幕原文当出处片段（±1 条，供检索命中后回喂模型当证据）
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

    emit stateChanged(QStringLiteral("抽取知识点…"));

    LlmUtils::ChatParams params;
    params.maxNewTokens = 2048;
    params.queueIfBusy = true; // 云端并发闸：与总结并跑时排队而非连环 429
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
