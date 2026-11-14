#include "cardgenerator.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <algorithm>

namespace {

constexpr int kPackCharBudget = 6000; // 每包（一次请求）的分段材料字符预算（输入侧）
constexpr int kCardsPerPack = 2;      // 每包最多卡片数（输出侧：详解 800 字/卡 × 2 ≈ 2800 tokens
                                      // + JSON 结构，留余量防输出上限截断——截断会整包解析失败）
// 并发在途请求数改档位联动（LlmUtils::cloudMaxInFlight，免费 2 / 收费 6）——
// 写死 3 在免费档超红线（2026-10-19 实测 3 路必 429），云端闸 queueIfBusy 兜底排队
constexpr int kPackMaxTokens = 4000;  // 单包输出预算：详解较长时防 JSON 被截断

QString hmsLabel(qint64 ms)
{
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

QString segmentBody(const SegmentFusion::ContentSegment &seg, int globalIdx,
                    const QVector<CardFrameNote> &notes)
{
    QString body = QStringLiteral("【段%1】%2-%3\n").arg(globalIdx).arg(hmsLabel(seg.startMs),
                                                                      hmsLabel(seg.endMs));
    if (!seg.userLabels.isEmpty())
        body += QStringLiteral("用户标注：%1\n").arg(seg.userLabels.join(QStringLiteral("、")));
    // 段内的画面文字（断点帧 OCR，二期结合断点画面）
    for (const CardFrameNote &n : notes) {
        if (n.timeMs >= seg.startMs && n.timeMs < seg.endMs && !n.ocrText.isEmpty())
            body += QStringLiteral("画面文字：%1\n").arg(n.ocrText);
    }
    body += QStringLiteral("字幕：\n");
    for (const Subtitle::Cue &c : seg.cues)
        body += QStringLiteral("[%1] %2\n").arg(hmsLabel(c.start), c.text);
    return body;
}

QString buildPackPrompt(const QStringList &bodies)
{
    return QStringLiteral(
        "你是网课知识卡片助手。下面是一节网课视频按时间切好的分段材料（段号为全局连续编号）。\n"
        "请为每个有实质内容的分段生成一张知识卡片，严格只输出一个 JSON 数组，"
        "不要输出任何解释文字或代码块标记，格式：\n"
        "[{\"idx\":段号,\"title\":\"简短标题(不超过12字)\","
        "\"summary\":\"本段核心内容概括(100~150字)\","
        "\"detail\":\"详细讲解(500~800字)\","
        "\"keywords\":[\"关键词1\",\"关键词2\"],"
        "\"type\":\"summary|keypoint|concept|formula|example\"}]\n"
        "规则：\n"
        "1. type 按内容选：summary=章节总结 keypoint=重点强调 concept=概念讲解 "
        "formula=公式推导 example=例题演示\n"
        "2. summary 是概括：说清这段讲了什么、结论是什么；detail 是详解："
        "把该段的知识内容展开讲透（定义/原理/推导步骤/例子/易错点/引申，按 type 定侧重，"
        "材料里有相关内容就讲到位，不要为篇幅刻意精简），"
        "忠实于字幕材料，不要编造材料里没有的内容，不要写套话\n"
        "3. detail 里可用「；」或换行分点，控制在 800 字以内，确保 JSON 完整不截断；"
        "detail 内对比/分类/参数类内容可用 Markdown 管道表格（| 列 | 列 |，换行用\\n），"
        "公式用普通字符不要用 LaTeX\n"
        "4. keywords 给 2~5 个该段关键词；idx 必须使用材料中的全局段号\n"
        "5. 纯片头曲/寒暄等无实质内容的分段直接跳过，不要为它输出条目\n\n"
        "分段材料：\n%1").arg(bodies.join(QStringLiteral("\n")));
}

} // namespace（匿名：材料/提示词构造到此为止）

// 解析相关纯函数：文件作用域的 CardParse（与头文件声明一致，供离线单测）
namespace CardParse {

QString stripJsonFences(const QString &in)
{
    QString s = in.trimmed();
    if (s.startsWith(QStringLiteral("```"))) {
        const int nl = s.indexOf(QLatin1Char('\n'));
        if (nl >= 0)
            s = s.mid(nl + 1);
        const int end = s.lastIndexOf(QStringLiteral("```"));
        if (end >= 0)
            s = s.left(end);
    }
    return s.trimmed();
}

// 解析一包模型输出 → 卡片列表（idx 映射回全局段的起止时间；坏条目丢弃不整体失败）
QVector<KnowledgeCard> parseCardsResponse(const QString &rawOut,
                                          const QVector<SegmentFusion::ContentSegment> &segments)
{
    QVector<KnowledgeCard> cards;
    QString s = stripJsonFences(rawOut);
    const int lb = s.indexOf(QLatin1Char('['));
    const int rb = s.lastIndexOf(QLatin1Char(']'));
    if (lb < 0 || rb <= lb)
        return cards;
    s = s.mid(lb, rb - lb + 1);

    QJsonParseError err{};
    QJsonDocument doc = QJsonDocument::fromJson(s.toUtf8(), &err);
    QJsonArray arr = doc.array();
    if (arr.isEmpty()) {
        // 容错：模型把数组包进对象（{"cards":[...]}）
        const QJsonObject o = doc.object();
        arr = o.value(QStringLiteral("cards")).toArray();
    }
    if (arr.isEmpty())
        return cards;

    QSet<int> usedIdx;
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        int idx = o.value(QStringLiteral("idx")).toInt(-1);
        // 编号纠偏：模型偶发把序号和段号连写（如 idx 给成 12 而材料只有 10 段，
        // 且标题形如"2. 标题"）——参照 clipfinder 的 unwrapDoubledIndex 经验，暂不深究，
        // 越界条目直接丢弃。
        if (idx < 1 || idx > segments.size())
            continue;
        if (usedIdx.contains(idx))
            continue; // 同段多条取第一条
        QString type = o.value(QStringLiteral("type")).toString().trimmed().toLower();
        if (type != QLatin1String("keypoint") && type != QLatin1String("concept")
            && type != QLatin1String("formula") && type != QLatin1String("example"))
            type = QStringLiteral("summary");

        KnowledgeCard c;
        c.type = KnowledgeCard::Segment;
        c.subType = type;
        c.title = o.value(QStringLiteral("title")).toString().trimmed().left(60);
        c.summary = o.value(QStringLiteral("summary")).toString().trimmed().left(4000);
        c.detail = o.value(QStringLiteral("detail")).toString().trimmed().left(6000);
        if (c.title.isEmpty() && c.summary.isEmpty())
            continue;
        const QJsonArray kws = o.value(QStringLiteral("keywords")).toArray();
        for (const QJsonValue &kv : kws) {
            const QString k = kv.toString().trimmed().left(30);
            if (!k.isEmpty() && !c.keywords.contains(k) && c.keywords.size() < 6)
                c.keywords << k;
        }
        const SegmentFusion::ContentSegment &seg = segments.at(idx - 1);
        c.startMs = seg.startMs;
        c.endMs = seg.endMs;
        usedIdx.insert(idx);
        cards << c;
    }
    return cards;
}

} // namespace CardParse

CardGenerator::CardGenerator(QObject *parent)
    : QObject(parent)
{
    if (available())
        Logger::instance().info(QStringLiteral("知识卡片：云端模式（%1 @ %2）")
                                    .arg(LlmUtils::onlineChatModel(),
                                         LlmUtils::onlineChatEndpoint()));
    else
        Logger::instance().info(QStringLiteral(
            "知识卡片：未配置在线 API Key——生成时将提示配置"
            "（open.bigmodel.cn 注册即得免费 GLM-4-Flash-250414）"));
}

CardGenerator::~CardGenerator()
{
    stop();
}

bool CardGenerator::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void CardGenerator::stop()
{
    ++m_generation;
    m_packQueue.clear();
    m_results.clear();
    m_failReasons.clear();
    m_packIndex = 0;
    m_packPending = 0;
    m_packTotal = 0;
    m_done = nullptr;
    m_busy = false;
    if (!m_replies.isEmpty()) {
        const auto replies = m_replies;
        m_replies.clear();
        for (QNetworkReply *r : replies)
            LlmUtils::cancelReply(r); // 各 finished 回调里 deleteLater 释放
    }
}

void CardGenerator::generateAsync(const QString &videoPath,
                                  const QVector<SegmentFusion::ContentSegment> &segments,
                                  const QVector<CardFrameNote> &notes)
{
    if (videoPath.isEmpty() || segments.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有知识卡片在生成中"));
        return;
    }
    if (!available()) {
        emit failed(videoPath, QStringLiteral(
                                   "未配置在线 API Key：请在「设置 → 在线 API」粘贴 Key"
                                   "（默认免费大模型 GLM-4-Flash-250414，open.bigmodel.cn 注册即得）"));
        return;
    }
    m_busy = true;
    m_path = videoPath;
    m_segments = segments;
    m_notes = notes;
    const int gen = ++m_generation;
    m_replies.clear();

    // 分段合包：按"每包最多 kCardsPerPack 张卡"装包（输出预算决定），同时尊重输入侧
    // 字符预算（超预算的单段独占一包，字幕截到预算内）
    QStringList bodies;
    QStringList pack;
    int packChars = 0;
    auto flushPack = [&pack, &packChars, &bodies]() {
        if (!pack.isEmpty()) {
            bodies << buildPackPrompt(pack);
            pack.clear();
            packChars = 0;
        }
    };
    for (int i = 0; i < segments.size(); ++i) {
        QString body = segmentBody(segments.at(i), i + 1, notes);
        if (body.size() > kPackCharBudget)
            body = body.left(kPackCharBudget) + QStringLiteral("\n…（字幕过长已截断）");
        if ((packChars + body.size() > kPackCharBudget && !pack.isEmpty())
            || pack.size() >= kCardsPerPack)
            flushPack();
        pack << body;
        packChars += body.size();
    }
    flushPack();

    m_packTotal = bodies.size();
    emit stateChanged(QStringLiteral("生成知识卡片… 共 %1 包").arg(m_packTotal));
    runBatch(bodies, [this, gen]() {
        if (gen != m_generation.load())
            return;
        QVector<KnowledgeCard> all;
        QString lastReason;
        int failedPacks = 0;
        for (int i = 0; i < m_results.size(); ++i) {
            all << m_results.at(i);
            if (m_results.at(i).isEmpty() && !m_failReasons.at(i).isEmpty()) {
                ++failedPacks;
                lastReason = m_failReasons.at(i);
            }
        }
        QString note;
        if (failedPacks > 0) {
            // 诚实反馈：部分包失败时交出其余结果，但注明覆盖不全（原因取最后一个）
            note = QStringLiteral("%1/%2 包失败已跳过：%3")
                       .arg(failedPacks)
                       .arg(m_packTotal)
                       .arg(lastReason.left(60));
        }
        std::sort(all.begin(), all.end(),
                  [](const KnowledgeCard &a, const KnowledgeCard &b) {
                      return a.startMs < b.startMs;
                  });
        for (KnowledgeCard &c : all) {
            c.path = m_path;
            // 配图：取时间段内第一个有缩略图的断点帧（二期结合断点画面）
            for (const CardFrameNote &n : m_notes) {
                if (n.timeMs >= c.startMs && n.timeMs < c.endMs && !n.jpgPath.isEmpty()) {
                    c.thumbPath = n.jpgPath;
                    break;
                }
            }
        }
        if (all.isEmpty()) {
            finishFail(lastReason.isEmpty() ? QStringLiteral("模型未返回有效知识卡片")
                                            : lastReason);
            return;
        }
        finish(all, note);
    });
}

void CardGenerator::runBatch(const QStringList &prompts, const std::function<void()> &done)
{
    const int gen = m_generation.load();
    m_packQueue = prompts;
    m_results = QVector<QVector<KnowledgeCard>>(prompts.size());
    m_failReasons = QVector<QString>(prompts.size());
    m_packIndex = 0;
    m_packPending = 0;
    m_done = done;
    for (int i = 0; i < qMin(LlmUtils::cloudMaxInFlight(), prompts.size()); ++i) // 档位联动上限
        launchBatch();
}

void CardGenerator::launchBatch()
{
    const int gen = m_generation.load(); // 仅供在途回调捕获做代次守卫
    if (m_packIndex >= m_packQueue.size()) {
        if (m_packPending == 0 && m_done) {
            const auto done = m_done;
            m_done = nullptr;
            done();
        }
        return;
    }
    const int idx = m_packIndex++;
    const int packNo = idx + 1;
    ++m_packPending;
    if (m_packTotal > 1)
        emit stateChanged(
            QStringLiteral("生成知识卡片… 第 %1/%2 包").arg(packNo).arg(m_packTotal));
    const auto onResult = [this, gen, idx](const QVector<KnowledgeCard> &cards,
                                           const QString &reason) {
        if (gen != m_generation.load())
            return;
        --m_packPending;
        m_results[idx] = cards;
        m_failReasons[idx] = reason;
        launchBatch(); // 补发下一包 / 收尾
    };

    LlmUtils::ChatParams params;
    params.maxNewTokens = kPackMaxTokens;
    params.queueIfBusy = true; // 云端并发闸：批量打包与其它云端任务并跑时排队
    params.temperature = 0.3;
    auto okGuard = [this, gen, idx, onResult](const QString &out) {
        if (gen != m_generation.load())
            return;
        QVector<KnowledgeCard> cards;
        QString reason;
        if (out.trimmed().isEmpty()) {
            reason = QStringLiteral("模型输出为空");
        } else {
            cards = CardParse::parseCardsResponse(out, m_segments);
            if (cards.isEmpty())
                reason = QStringLiteral("卡片解析失败（模型输出不是约定的 JSON 数组）");
        }
        onResult(cards, reason);
    };
    auto failGuard = [this, gen, idx, onResult](const QString &reason) {
        if (gen != m_generation.load())
            return;
        onResult({}, QStringLiteral("%1（请检查网络与 API Key）").arg(reason));
    };
    QNetworkReply *reply =
        LlmUtils::postChat(m_packQueue.at(idx), params, okGuard, failGuard);
    if (reply) { // 并发闸排队时返回空：结果照常经回调送达
        m_replies.insert(reply);
        // reply 由 LlmUtils 在 finished 后 deleteLater；销毁时从在途集合摘除
        connect(reply, &QObject::destroyed, this, [this, reply]() { m_replies.remove(reply); });
    }
}

void CardGenerator::finish(const QVector<KnowledgeCard> &cards, const QString &note)
{
    // 调用方（done 回调）已做代次守卫；这里只负责复位忙标志并交出结果
    m_busy = false;
    emit finished(m_path, cards, note);
}

void CardGenerator::finishFail(const QString &reason)
{
    const int gen = m_generation.load();
    if (gen != m_generation.load())
        return;
    m_busy = false;
    emit failed(m_path, reason);
}
