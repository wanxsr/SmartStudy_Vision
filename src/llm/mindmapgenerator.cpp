#include "mindmapgenerator.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <memory>

// ===== MindMapGenerator 实现 =====
// 材料按行编号 → 模型回 JSON 层级（叶子带 ref 行号）→ ref 反查时间/来源/原文。

namespace {

// 行内第一个时间戳（[HH:MM:SS] / [MM:SS] / 裸 HH:MM:SS）→ 毫秒，并从文本抹掉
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
const QRegularExpression &listMarkerRe()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(?:\\(\\s*\\d{1,2}\\s*\\)"
                       "|\\d{1,2}\\s*[)）、]"
                       "|\\d{1,2}[.．](?=\\s)"
                       "|[一二三四五六七八九十]{1,3}\\s*[、）.．])\\s*"));
    return re;
}

QString buildPrompt(const QVector<MindMapGenerator::MaterialLine> &lines,
                    const QString &retryNote)
{
    QString body;
    body.reserve(lines.size() * 48);
    for (int i = 0; i < lines.size(); ++i)
        body += QStringLiteral("%1. %2\n").arg(i + 1).arg(lines.at(i).text);

    return QStringLiteral(
        "你是课堂视频的思维导图整理助手。下面是某节课的内容总结、知识点、知识卡片与断点"
        "（已按行编号）。请把这份材料整理成一张层级思维导图，严格输出一个 JSON 对象"
        "（不要 markdown 代码块、不要任何解释文字），格式：\n"
        "{\"title\":\"视频主题\",\"children\":[{\"title\":\"分支\","
        "\"children\":[{\"title\":\"要点\",\"ref\":12}]}]}\n"
        "规则：\n"
        "1. 顶层 title 是整节课的主题（不超过 10 字）；\n"
        "2. 顶层 children 是 3~6 个分支；每个分支 2~6 个子节点；子节点下可以再挂 1~3 个"
        "叶子；总层数（不含顶层）最多 3 层，用不满就少挂，不要为了凑层硬造；"
        "全部节点加起来不得超过 50 个——宁可精简，也绝不能因为节点太多把 JSON 写到一半；\n"
        "3. 叶子节点必须带 ref 字段 = 下面清单里真实存在的行号，指出这个要点来自哪一行；"
        "分支节点不带 ref；\n"
        "4. 所有 title 都要短（不超过 12 字），是提炼概括而不是照抄原句；\n"
        "5. 同名节点全图绝不允许重复：材料里同一概念/要点出现多少次都只建一个节点，"
        "只挑最典型的一个行号当 ref，其余出处直接舍弃；不要解释、不要注释；\n"
        "6. 逐行转写不是整理：先把材料归类成不同分支，每个分支只挑 2~6 个真正有信息量"
        "的要点做叶子；严禁把清单的每一行都机械变成一个叶子、严禁用「质心定义」「XX 概念」"
        "这类无信息量的词当标题；输出前检查每个 { 和 } 都正确配对；\n"
        "确实无法整理时只输出 {\"title\":\"无\"}。"
        "%1\n\n"
        "材料：\n%2").arg(retryNote, body);
}

} // namespace

MindMapGenerator::MindMapGenerator(QObject *parent)
    : QObject(parent)
{
}

MindMapGenerator::~MindMapGenerator()
{
    stop();
}

bool MindMapGenerator::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void MindMapGenerator::stop()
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

QVector<MindMapGenerator::MaterialLine> MindMapGenerator::buildMaterialLines(
    const QString &summary, const QVector<KnowledgePoint> &points,
    const QVector<KnowledgeCard> &cards, const QVector<QPair<qint64, QString>> &clips,
    int maxLines)
{
    QVector<MaterialLine> lines;
    QSet<QString> seen; // 同文去重（卡片管线会把概念卡同步进知识点库，两路材料天然重叠）

    auto push = [&](qint64 ms, const QString &text, int source) {
        const QString t = text.simplified();
        if (t.isEmpty() || lines.size() >= maxLines)
            return;
        const QString key = t.toLower();
        if (seen.contains(key))
            return;
        seen.insert(key);
        lines << MaterialLine{ms, t, source};
    };

    // 一、内容总结：逐行清洗（去 markdown 标题/列表符/序号/加粗，时间戳抹掉自留）
    const QStringList raw = summary.split(QLatin1Char('\n'));
    for (const QString &r : raw) {
        QString line = r.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const qint64 ms = takeTime(&line);
        line.remove(QStringLiteral("**"));
        while (!line.isEmpty() && QStringLiteral("*-+•").contains(line.at(0)))
            line.remove(0, 1);
        line.remove(listMarkerRe());
        line = line.trimmed();
        if (line.size() < 2)
            continue;
        push(ms < 0 ? 0 : ms, line, MindMap::Summary);
        if (lines.size() >= maxLines)
            return lines;
    }
    // 二、知识点：term 为主、片段补充上下文（供叶子 tooltip）。同名术语只取首条——
    // 同一术语的多条记录（不同出处片段）文本各不相同，exact-text 去重拦不住，
    // 会诱导模型按行复制出同名节点（2026-10-18 实测退化）
    QSet<QString> seenTerms;
    for (const KnowledgePoint &p : points) {
        if (p.term.trimmed().isEmpty())
            continue;
        const QString termKey = p.term.trimmed().toLower();
        if (seenTerms.contains(termKey))
            continue;
        seenTerms.insert(termKey);
        QString text = p.term.trimmed();
        const QString snip = p.snippet.trimmed();
        if (!snip.isEmpty() && snip != text)
            text += QStringLiteral("：%1").arg(snip.left(60));
        push(p.startMs, text, MindMap::Point);
    }
    // 三、知识卡片（只取分段卡：答疑/总览卡不是知识结构）。概括放宽到 120 字——
    // 深化后的卡片概括信息量足够当导图叶子注解，详解不进导图（叶子须短）。
    // 同名卡只取首条（与知识点同名去重同理）
    QSet<QString> seenCardTitles;
    for (const KnowledgeCard &c : cards) {
        if (c.type != KnowledgeCard::Segment || c.title.trimmed().isEmpty())
            continue;
        const QString cardKey = c.title.trimmed().toLower();
        if (seenCardTitles.contains(cardKey))
            continue;
        seenCardTitles.insert(cardKey);
        QString text = QStringLiteral("卡片｜%1").arg(c.title.trimmed());
        const QString sm = c.summary.trimmed();
        if (!sm.isEmpty())
            text += QStringLiteral("：%1").arg(sm.left(120));
        push(c.startMs, text, MindMap::Card);
    }
    // 四、断点标签（同名标签只取首条，理由同上）
    QSet<QString> seenClipLabels;
    for (const auto &cl : clips) {
        const QString label = cl.second.trimmed();
        if (label.isEmpty())
            continue;
        const QString labelKey = label.toLower();
        if (seenClipLabels.contains(labelKey))
            continue;
        seenClipLabels.insert(labelKey);
        push(cl.first, QStringLiteral("断点｜%1").arg(label), MindMap::Clip);
    }
    return lines;
}

void MindMapGenerator::generateAsync(const QString &videoPath,
                                     const QVector<MaterialLine> &lines)
{
    if (videoPath.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有思维导图生成在进行"));
        return;
    }
    if (!available()) {
        emit failed(videoPath,
                    QStringLiteral("未配置在线 API Key：请在「设置 → 在线 API」粘贴 Key"));
        return;
    }
    if (lines.isEmpty()) {
        emit failed(videoPath,
                    QStringLiteral("没有可用材料：请先生成内容总结/知识卡片，或添加断点"));
        return;
    }

    m_busy = true;
    const int gen = ++m_generation;
    m_reply = nullptr;
    m_hasRetryFallback = false;
    m_queueCancel = std::make_shared<std::atomic<bool>>(false); // 本轮排队请求的取消句柄

    emit stateChanged(QStringLiteral("整理思维导图…"));
    startRequest(gen, videoPath, lines, 0, QString());
}

void MindMapGenerator::startRequest(int gen, const QString &videoPath,
                                    const QVector<MaterialLine> &lines, int attempt,
                                    const QString &rejectReason)
{
    LlmUtils::ChatParams params;
    // 4000：单次输出预算给足余量（2048 实测被大材料截断 → JSON 无效）；
    // 即便仍截断，MindMap::parseLlmJson 的截断抢救也能补齐救活
    params.maxNewTokens = 4000;
    // 0.2 → 0.6 + presence_penalty 0.8（2026-10-19 实测抓包：低温下模型塌缩成
    // 复读循环——"质心位置" 重复 365 次直到截断；升温+重复惩罚双管治理，
    // "组织归类"任务本身也不需要低温求稳）
    params.temperature = 0.6;
    params.presencePenalty = 0.8;
    // 云端并发闸：与其他批量管线（总结/卡片/知识点）并跑时排队而非连环 429
    params.queueIfBusy = true;
    params.cancelFlag = m_queueCancel; // stop() 可撤回还在闸里排队的请求

    // 被质量体检退回的第二次请求：把不达标原因写进提示词纠偏
    QString retryNote;
    if (attempt > 0)
        retryNote = QStringLiteral(
                        "\n6. 上一次整理不合格（%1）。请重新整理：把材料的不同部分"
                        "归纳进不同分支，建立两级以上层级；每个叶子都带真实存在的 ref 行号，"
                        "覆盖材料从头到尾的各个部分。")
                        .arg(rejectReason);

    // ref 反查：行号 → 时间/来源/原文（越界行号 = 模型编的，叶子退化为无出处节点）
    auto resolve = [lines](int ref, qint64 *ms, int *source, QString *note) {
        if (ref < 1 || ref > lines.size())
            return;
        const MaterialLine &l = lines.at(ref - 1);
        if (ms)
            *ms = l.ms > 0 ? l.ms : -1;
        if (source)
            *source = l.source;
        if (note)
            *note = l.text;
    };

    // 流式进度（2026-10-18）：生成期间任务行不再是静态"整理思维导图…"——
    // 每累计 256 字刷一次，附按 "title" 键数出的近似节点数
    auto lastReported = std::make_shared<int>(0);
    const auto onDelta = [this, gen, lastReported](const QString &acc) {
        if (gen != m_generation.load())
            return;
        if (acc.size() - *lastReported < 256)
            return;
        *lastReported = acc.size();
        const int approxNodes = acc.count(QLatin1String("\"title\""));
        emit stateChanged(QStringLiteral("整理思维导图… 已生成 %1 字%2")
                              .arg(acc.size())
                              .arg(approxNodes > 0
                                       ? QStringLiteral("（约 %1 个节点）").arg(approxNodes)
                                       : QString()));
    };

    const int withTsLines = std::count_if(lines.cbegin(), lines.cend(),
                                          [](const MaterialLine &l) { return l.ms > 0; });

    QNetworkReply *reply = LlmUtils::postChat(
        buildPrompt(lines, retryNote), params,
        [this, gen, videoPath, lines, attempt, withTsLines, resolve](const QString &text) {
            if (gen != m_generation.load())
                return; // 已被 stop() 作废
            m_busy = false;
            MindMap::Node root;
            if (!MindMap::parseLlmJson(text, resolve, &root) || root.children.isEmpty()
                || root.title == QStringLiteral("无")) {
                // 全量原文落盘（2026-10-19）：日志只留末尾 120 字不够诊断穿透抢救链的
                // 罕见坏形态；原文存 AppData/logs/，文件路径写日志，下次可直接复现
                QString dumpPath;
                {
                    const QDir logDir(QStandardPaths::writableLocation(
                        QStandardPaths::AppDataLocation)
                        + QStringLiteral("/logs"));
                    if (logDir.mkpath(QStringLiteral("."))) {
                        dumpPath = logDir.absoluteFilePath(
                            QStringLiteral("mindmap_fail_%1.txt")
                                .arg(QDateTime::currentDateTime().toString(
                                    QStringLiteral("yyyyMMdd_hhmmss"))));
                        QFile f(dumpPath);
                        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                            f.write(text.toUtf8());
                        else
                            dumpPath.clear();
                    }
                }
                Logger::instance().warn(QStringLiteral(
                    "思维导图：模型输出无法整理成导图（len=%1）开头120字：%2 … "
                    "末尾120字：%3%4")
                                            .arg(text.size())
                                            .arg(text.left(120).simplified())
                                            .arg(text.right(120))
                                            .arg(dumpPath.isEmpty()
                                                     ? QString()
                                                     : QStringLiteral(" 全文已存：%1").arg(dumpPath)));
                // 解析失败自动重试一次（与质量体检共用 attempt 通道）：偶发的非法 JSON
                // 不再让整个任务直接失败——重试仍失败才放弃（2026-10-19 用户实测
                // 修复版仍有 1/次 穿透，宁可多一次 ~10s 请求换取链路自愈）
                if (attempt == 0) {
                    emit stateChanged(QStringLiteral("模型输出异常，自动重试…"));
                    m_busy = true;
                    startRequest(gen, videoPath, lines, 1,
                                 QStringLiteral("上一次输出不是合法 JSON（原文已存日志），"
                                                "请严格输出配对正确的 JSON"));
                    return;
                }
                // 重试轮彻底失败：第一轮若有可用成果（被质量体检退回的那份）回落采用
                if (m_hasRetryFallback) {
                    Logger::instance().warn(
                        QStringLiteral("思维导图：重试输出无效，回落采用第一轮结果"));
                    emit finished(videoPath, m_retryFallback);
                    return;
                }
                emit failed(videoPath,
                            QStringLiteral("未能从材料整理出思维导图（模型两次输出均无效，"
                                           "原文已存日志）"));
                return;
            }
            // 质量体检（2026-10-18）：明显退化（节点过少/分支过少/全平铺/叶子大量缺
            // 出处）自动换措辞重试一次——省掉"等两分钟→失败→用户手动再等两分钟"。
            // 重试仍不达标则接受第二次结果（聊胜于无），不再循环。
            const QString bad = MindMap::assessQuality(root, lines.size(), withTsLines);
            if (!bad.isEmpty() && attempt == 0) {
                Logger::instance().warn(
                    QStringLiteral("思维导图：质量体检未过（%1），自动重试").arg(bad));
                emit stateChanged(QStringLiteral("导图质量自检未过（%1），自动重试…").arg(bad));
                m_retryFallback = root; // 暂存：重试轮失败时回落采用（聊胜于无）
                m_hasRetryFallback = true;
                m_busy = true;
                startRequest(gen, videoPath, lines, 1, bad);
                return;
            }
            if (!bad.isEmpty())
                Logger::instance().warn(
                    QStringLiteral("思维导图：重试后体检仍未过（%1），接受结果").arg(bad));
            emit finished(videoPath, root);
        },
        [this, gen, videoPath, attempt](const QString &reason) {
            if (gen != m_generation.load())
                return;
            m_busy = false;
            // 重试轮网络层失败（429/超时等）：第一轮有可用成果则回落采用，
            // 别让重试把已经拿到手的结果拖垮
            if (attempt > 0 && m_hasRetryFallback) {
                Logger::instance().warn(QStringLiteral(
                    "思维导图：重试请求失败（%1），回落采用第一轮结果").arg(reason));
                emit finished(videoPath, m_retryFallback);
                return;
            }
            emit failed(videoPath, reason);
        });

    m_reply = reply;
    // reply 由 LlmUtils 在 finished 后 deleteLater；销毁时摘除（判等防误清下一个请求）
    connect(reply, &QObject::destroyed, this, [this, reply]() {
        if (m_reply == reply)
            m_reply = nullptr;
    });
}
