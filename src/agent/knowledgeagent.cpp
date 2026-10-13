// ===== 知识助手意图引擎实现：云端 JSON 意图 + 离线关键词规则兜底 =====
#include "knowledgeagent.h"

#include "logger.h"
#include "llmutils.h"
#include "settingsdialog.h"

#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>

namespace {

// 云端可输出的动作全集（白名单校验，防模型编造）
const QSet<QString> &knownActions()
{
    static const QSet<QString> set = {
        QStringLiteral("summary"),       QStringLiteral("knowledge_points"),
        QStringLiteral("cards"),        QStringLiteral("mindmap"),
        QStringLiteral("ai_clips"),     QStringLiteral("ask"),
        QStringLiteral("search"),       QStringLiteral("seek"),
        QStringLiteral("subtitle"),     QStringLiteral("open_knowledge"),
        QStringLiteral("generate_doc"), QStringLiteral("maintain"),
        QStringLiteral("quiz"),         QStringLiteral("keyframes"),
        QStringLiteral("frame"),        QStringLiteral("chat")
    };
    return set;
}

QString fmtClock(qint64 ms)
{
    return LlmUtils::formatDuration(static_cast<qint64>(ms / 1000));
}

// 从句子里抽"关注点"：引号内容优先（「」『』“”‘’""''），其次"关注/围绕/讲到 X 的"，
// 都没有返回空串（= AI 自动断点按默认主题切分）。
QString extractGuidance(const QString &s)
{
    static const QStringList pairs = {
        QStringLiteral("「」"), QStringLiteral("『』"), QStringLiteral("\u201C\u201D"),
        QStringLiteral("\u2018\u2019"), QStringLiteral("\"\""), QStringLiteral("''")
    };
    for (const QString &p : pairs) {
        const int b = s.indexOf(p.left(1));
        if (b >= 0) {
            const int e = s.indexOf(p.right(1), b + 1);
            if (e > b) {
                const QString inner = s.mid(b + 1, e - b - 1).trimmed();
                if (!inner.isEmpty())
                    return inner;
            }
        }
    }
    static const QRegularExpression lead(
        QStringLiteral("(?:关注|围绕|讲到|关于|涉及|提到)\\s*([^，。,.?!？；;的地]{1,20})"));
    const auto m = lead.match(s);
    if (m.hasMatch()) {
        const QString g = m.captured(1).trimmed();
        if (!g.isEmpty())
            return g;
    }
    return QString();
}

// 搜索词抽取：剥掉句首的客套/动词引导与句尾语气词，剩下的作为关键词。
// "帮我搜一下二叉树的遍历" → "二叉树的遍历"。
QString extractSearchKeyword(const QString &s)
{
    static const QRegularExpression lead(QStringLiteral(
        "^\\s*(?:帮我|请您?|麻烦|给我|帮忙|劳驾)?\\s*"
        "(?:搜索一下|搜索|检索一下|检索|查找一下|查找|搜一下|找一下|找找|搜|找|查)\\s*"
        "(?:一下|关于|讲到|提到的?)?\\s*"));
    static const QRegularExpression tailPunct(QStringLiteral("[\\s，。,.！!？?；;：:]+$"));
    static const QRegularExpression tailModal(QStringLiteral("(?:一下吧|一下|呗|吧|呢|啊|嘛|呀)+$"));
    QString kw = s;
    kw.remove(lead);
    kw.remove(tailPunct);
    kw.remove(tailModal);
    return kw.trimmed();
}

// 维护类动词：句子带这些词时是对已有内容的"编辑指令"而非"生成请求"
//（如"删掉第三张卡片"≠重新生成卡片）→ 不被生成类关键词规则抢先，放行给云端解析。
bool hasEditVerb(const QString &low)
{
    static const QStringList verbs = {
        QStringLiteral("删除"), QStringLiteral("删掉"), QStringLiteral("去掉"),
        QStringLiteral("清除"), QStringLiteral("移除"), QStringLiteral("改名"),
        QStringLiteral("重命名"), QStringLiteral("新增"), QStringLiteral("添加"),
        QStringLiteral("加上"), QStringLiteral("修改"), QStringLiteral("改一下")
    };
    for (const QString &v : verbs)
        if (low.contains(v))
            return true;
    return false;
}

} // namespace

QString agentActionName(const QString &action)
{
    if (action == QLatin1String("summary"))
        return QStringLiteral("内容总结");
    if (action == QLatin1String("knowledge_points"))
        return QStringLiteral("知识点抽取");
    if (action == QLatin1String("cards"))
        return QStringLiteral("知识卡片生成");
    if (action == QLatin1String("mindmap"))
        return QStringLiteral("思维导图生成");
    if (action == QLatin1String("generate_doc"))
        return QStringLiteral("知识文档生成");
    if (action == QLatin1String("maintain"))
        return QStringLiteral("知识维护");
    if (action == QLatin1String("quiz"))
        return QStringLiteral("自测题生成");
    if (action == QLatin1String("keyframes"))
        return QStringLiteral("关键画面挑选");
    if (action == QLatin1String("frame"))
        return QStringLiteral("画面截取");
    if (action == QLatin1String("terms_graph"))
        return QStringLiteral("术语网"); // 已下线，仅用于优雅回执
    if (action == QLatin1String("ai_clips"))
        return QStringLiteral("AI 自动标签");
    if (action == QLatin1String("ask"))
        return QStringLiteral("答疑");
    if (action == QLatin1String("search"))
        return QStringLiteral("字幕搜索");
    if (action == QLatin1String("seek"))
        return QStringLiteral("跳转播放");
    if (action == QLatin1String("subtitle"))
        return QStringLiteral("识别字幕");
    if (action == QLatin1String("open_knowledge"))
        return QStringLiteral("打开知识中心");
    if (action == QLatin1String("chat"))
        return QStringLiteral("对话");
    return action;
}

bool agentActionNeedsVideo(const QString &action)
{
    return action != QLatin1String("chat") && action != QLatin1String("unknown");
}

namespace AgentRules {

qint64 parseTimeTextMs(const QString &text)
{
    // 1) 时:分:秒
    static const QRegularExpression hms(
        QStringLiteral("(\\d{1,2})[:：](\\d{1,2})[:：](\\d{1,2})"));
    auto m = hms.match(text);
    if (m.hasMatch())
        return (m.captured(1).toInt() * 3600 + m.captured(2).toInt() * 60
                + m.captured(3).toInt())
               * 1000LL;
    // 2) 分:秒
    static const QRegularExpression ms(
        QStringLiteral("(\\d{1,3})[:：](\\d{1,2})(?![:：\\d])"));
    m = ms.match(text);
    if (m.hasMatch())
        return (m.captured(1).toInt() * 60 + m.captured(2).toInt()) * 1000LL;
    // 3) N小时(N分(N秒))
    static const QRegularExpression hourPat(QStringLiteral(
        "(\\d{1,2})\\s*小时(?:(\\d{1,3})\\s*分(?:钟)?(?:(\\d{1,3})\\s*秒)?)?"));
    m = hourPat.match(text);
    if (m.hasMatch())
        return (m.captured(1).toInt() * 3600 + m.captured(2).toInt() * 60
                + m.captured(3).toInt())
               * 1000LL;
    // 4) N分钟(N秒) / 第N分钟
    static const QRegularExpression minPat(
        QStringLiteral("第?\\s*(\\d{1,3})\\s*分(?:钟)?\\s*(?:(\\d{1,3})\\s*秒)?"));
    m = minPat.match(text);
    if (m.hasMatch())
        return (m.captured(1).toInt() * 60 + m.captured(2).toInt()) * 1000LL;
    // 5) N秒
    static const QRegularExpression secPat(QStringLiteral("(\\d{1,4})\\s*秒"));
    m = secPat.match(text);
    if (m.hasMatch())
        return m.captured(1).toInt() * 1000LL;
    return -1;
}

// 跳转方案：相对进退优先判（快进/倒退类动词且不带「到/定位」——"快进10秒"
// 是从当前位置前进 10 秒；旧实现把它当"跳到 0:10"，用户报"与时间有关的总出
// 问题"的主因之一），其次开头/结尾，最后绝对时刻。
SeekPlan planSeek(const QString &utterance, const QString &timeText,
                  qint64 positionMs, qint64 durationMs, qint64 stepSec)
{
    const QString u = utterance.trimmed();
    const QString low = u.toLower();
    const QString tt = timeText.trimmed();
    const bool toMark = low.contains(QStringLiteral("到")) || low.contains(QStringLiteral("定位"));
    const bool fwd = low.contains(QStringLiteral("快进")) || low.contains(QStringLiteral("前进"))
                     || low.contains(QStringLiteral("往后")) || low.contains(QStringLiteral("向后"));
    const bool back = low.contains(QStringLiteral("倒退")) || low.contains(QStringLiteral("回退"))
                      || low.contains(QStringLiteral("退后")) || low.contains(QStringLiteral("往回"));
    SeekPlan p;

    // 1) 相对快进/倒退
    if ((fwd || back) && !toMark) {
        qint64 delta = parseTimeTextMs(tt.isEmpty() ? u : tt);
        if (delta <= 0)
            delta = qMax<qint64>(1, stepSec) * 1000; // 裸"快进/倒退"：按设置步长
        p.kind = SeekPlan::Relative;
        p.delta = fwd ? delta : -delta;
        p.ms = qMax<qint64>(0, positionMs + p.delta);
        if (durationMs > 0)
            p.ms = qMin(p.ms, qMax<qint64>(0, durationMs - 500));
        return p;
    }
    // 2) 开头 / 结尾
    if (low.contains(QStringLiteral("开头")) || low.contains(QStringLiteral("片头"))
        || low.contains(QStringLiteral("起点"))) {
        p.kind = SeekPlan::Head;
        p.ms = 0;
        return p;
    }
    if (low.contains(QStringLiteral("结尾")) || low.contains(QStringLiteral("片尾"))) {
        p.kind = SeekPlan::Tail;
        p.ms = durationMs > 0 ? qMax<qint64>(0, durationMs - 1000) : 0;
        return p;
    }
    // 3) 绝对时刻
    const qint64 t = parseTimeTextMs(tt.isEmpty() ? u : tt);
    if (t >= 0) {
        p.kind = SeekPlan::Absolute;
        p.ms = t;
        return p;
    }
    return p; // Invalid：回执追问
}

AgentCommand matchRule(const QString &utterance, const QString &lastAction)
{
    AgentCommand cmd;
    const QString s = utterance.trimmed();
    const QString low = s.toLower(); // 拉丁词大小写不敏感；中文不受影响

    // ---- 跳转：绝对时刻（"跳到12:30"）、相对进退（"快进10秒"）、开头结尾
    //（"回到开头"/"跳到片尾"）。相对/绝对/开头的区分在 planSeek（执行端）做，
    // 这里只判断"这是一句跳转指令"：带明确时间+跳转动词、跳转动词+开头结尾词、
    // 或明确的快进/倒退（无"到/定位"，允许没说时间——按设置步长进退）----
    const qint64 t = parseTimeTextMs(s);
    const bool jumpVerb = low.contains(QStringLiteral("跳")) || low.contains(QStringLiteral("定位"))
                          || low.contains(QStringLiteral("回到"));
    const bool relVerb = low.contains(QStringLiteral("快进")) || low.contains(QStringLiteral("前进"))
                         || low.contains(QStringLiteral("倒退")) || low.contains(QStringLiteral("回退"));
    const bool strongRel = low.contains(QStringLiteral("快进")) || low.contains(QStringLiteral("倒退"));
    const bool headTail = low.contains(QStringLiteral("开头")) || low.contains(QStringLiteral("片头"))
                          || low.contains(QStringLiteral("结尾")) || low.contains(QStringLiteral("片尾"));
    // 问句优先："快进和倍速有什么区别"带"快进"但是问用法，不是指令
    const bool questionish = low.contains(QStringLiteral("什么")) || low.contains(QStringLiteral("怎么"))
                             || low.contains(QStringLiteral("怎样")) || low.contains(QStringLiteral("如何"))
                             || low.contains(QStringLiteral("为什么")) || low.contains(QStringLiteral("吗"))
                             || low.contains(QStringLiteral("区别")) || low.contains(QStringLiteral("意思"))
                             || low.contains(QStringLiteral("介绍")) || low.contains(QStringLiteral("讲讲"));
    if (!questionish
        && ((t >= 0 && (jumpVerb || relVerb)) || (jumpVerb && headTail)
            || (strongRel && !low.contains(QStringLiteral("到"))
                && !low.contains(QStringLiteral("定位"))))) {
        cmd.action = QStringLiteral("seek");
        cmd.timeText = s;
        return cmd;
    }

    // ---- 打开知识中心（导航意图优先于生成意图："打开知识中心看看导图"是看页不是生成）----
    if (low.contains(QStringLiteral("知识中心"))
        || (low.contains(QStringLiteral("打开")) && low.contains(QStringLiteral("知识")))) {
        cmd.action = QStringLiteral("open_knowledge");
        if (low.contains(QStringLiteral("术语")))
            cmd.view = QStringLiteral("graph");
        else if (low.contains(QStringLiteral("导图")))
            cmd.view = QStringLiteral("mindmap");
        else if (low.contains(QStringLiteral("卡片")))
            cmd.view = QStringLiteral("cards");
        else if (low.contains(QStringLiteral("知识点")))
            cmd.view = QStringLiteral("points");
        else
            cmd.view = QStringLiteral("summary");
        return cmd;
    }
    // ---- 知识文档 ----
    if (low.contains(QStringLiteral("文档"))) {
        cmd.action = QStringLiteral("generate_doc");
        return cmd;
    }
    // ---- 自测题 / 关键画面（先于生成类关键词判，防"出题卡片"类歧义）----
    if (low.contains(QStringLiteral("自测")) || low.contains(QStringLiteral("考考我"))
        || low.contains(QStringLiteral("出题")) || low.contains(QStringLiteral("测验"))
        || low.contains(QStringLiteral("练习题")) || low.contains(QStringLiteral("道题"))) {
        cmd.action = QStringLiteral("quiz");
        return cmd;
    }
    if (low.contains(QStringLiteral("关键画面")) || low.contains(QStringLiteral("挑几张"))
        || low.contains(QStringLiteral("截图挑选")) || low.contains(QStringLiteral("配图"))) {
        cmd.action = QStringLiteral("keyframes");
        return cmd;
    }
    // ---- 画面截取（看某一帧/现在画面；须在关键画面之后判——"挑关键画面"不归这里）----
    // 复合句防误触发：句里同时有生成类词（总结/卡片/导图/出题…）时是"要带画面的生成
    // 需求"而非单帧截取 → 不抢，放行给后面的生成规则/云端解析
    //（实测踩坑："重新生成总结，我要对题目的截图"被截图规则抢走、截了片头帧）
    const bool wantsGeneration = low.contains(QStringLiteral("总结"))
                                 || low.contains(QStringLiteral("卡片"))
                                 || low.contains(QStringLiteral("导图"))
                                 || low.contains(QStringLiteral("知识点"))
                                 || low.contains(QStringLiteral("出题"))
                                 || low.contains(QStringLiteral("道题"))
                                 || low.contains(QStringLiteral("自测"));
    if ((low.contains(QStringLiteral("画面")) || low.contains(QStringLiteral("截图"))
         || low.contains(QStringLiteral("截个图")) || low.contains(QStringLiteral("截屏"))
         || low.contains(QStringLiteral("帧")))
        && !wantsGeneration) {
        cmd.action = QStringLiteral("frame");
        cmd.timeText = s; // 无时间词时 dispatch 回退当前播放位置
        return cmd;
    }
    // ---- 术语网（已下线：dispatch 优雅回执并引导到知识文档）----
    if (low.contains(QStringLiteral("术语网")) || low.contains(QStringLiteral("术语关系"))) {
        cmd.action = QStringLiteral("terms_graph");
        return cmd;
    }
    // ---- 思维导图（在"知识点"之前判，防"生成知识点导图"误分）----
    if (low.contains(QStringLiteral("导图"))) {
        cmd.action = QStringLiteral("mindmap");
        return cmd;
    }
    // ---- 知识卡片（带维护动词的是编辑指令 → 放行给云端解析 maintain）----
    if (low.contains(QStringLiteral("卡片")) && !hasEditVerb(low)) {
        cmd.action = QStringLiteral("cards");
        return cmd;
    }
    // ---- 知识点（同上）----
    if (low.contains(QStringLiteral("知识点")) && !hasEditVerb(low)) {
        cmd.action = QStringLiteral("knowledge_points");
        return cmd;
    }
    // ---- 内容总结 ----
    if ((low.contains(QStringLiteral("总结")) || low.contains(QStringLiteral("概要"))
         || low.contains(QStringLiteral("小结")) || low.contains(QStringLiteral("笔记")))
        && !hasEditVerb(low)) {
        cmd.action = QStringLiteral("summary");
        return cmd;
    }
    // ---- AI 自动标签（断点的新名字；两个词都能听懂）----
    if (low.contains(QStringLiteral("断点")) || low.contains(QStringLiteral("标签"))) {
        cmd.action = QStringLiteral("ai_clips");
        cmd.guidance = extractGuidance(s);
        return cmd;
    }
    // ---- 识别字幕（显式要求；生成总结/卡片等已在上面截获）----
    if (low.contains(QStringLiteral("字幕"))
        && (low.contains(QStringLiteral("识别")) || low.contains(QStringLiteral("生成"))
            || low.contains(QStringLiteral("做字幕")) || low.contains(QStringLiteral("没字幕")))) {
        cmd.action = QStringLiteral("subtitle");
        return cmd;
    }
    // ---- 刷新（通用兜底：刷新术语网之外的"刷新"也归术语网）----
    if (low.contains(QStringLiteral("刷新"))) {
        cmd.action = QStringLiteral("terms_graph");
        return cmd;
    }
    // ---- 搜索字幕（含"跳到讲到 X 的地方"这种无时间的跳转）----
    // 注：裸"找"不触发（"想找你聊聊"这类误伤面太大），须是明确的搜索动词。
    const bool searchVerb = low.contains(QStringLiteral("搜")) || low.contains(QStringLiteral("查找"))
                            || low.contains(QStringLiteral("找一下"))
                            || low.contains(QStringLiteral("找找"))
                            || low.contains(QStringLiteral("检索"));
    const bool jumpToTopic = low.contains(QStringLiteral("跳")) && t < 0
                             && (low.contains(QStringLiteral("讲到"))
                                 || low.contains(QStringLiteral("关于"))
                                 || low.contains(QStringLiteral("说")));
    if (searchVerb || jumpToTopic) {
        QString kw = extractSearchKeyword(s);
        if (jumpToTopic) { // "跳到讲到栈的地方" → 取"栈"附近词
            static const QRegularExpression topicPat(
                QStringLiteral("(?:讲到|关于|说到)\\s*([^，。,.?!？]{1,24})"));
            const auto m = topicPat.match(s);
            if (m.hasMatch()) {
                kw = m.captured(1).trimmed();
                static const QRegularExpression placeTail(QStringLiteral("(?:的地方)+$"));
                kw.remove(placeTail); // "栈的地方" → "栈"
            }
        }
        if (!kw.isEmpty()) {
            cmd.action = QStringLiteral("search");
            cmd.keyword = kw;
            return cmd;
        }
    }
    // ---- 答疑：问句特征（含提炼/罗列类——走答疑管线的"通览提炼"模式，逐条带时间）----
    if (s.endsWith(QStringLiteral("？")) || s.endsWith(QStringLiteral("?"))
        || low.contains(QStringLiteral("吗")) || low.contains(QStringLiteral("什么"))
        || low.contains(QStringLiteral("为什么")) || low.contains(QStringLiteral("怎么"))
        || low.contains(QStringLiteral("如何")) || low.contains(QStringLiteral("解释"))
        || low.contains(QStringLiteral("区别")) || low.contains(QStringLiteral("含义"))
        || low.contains(QStringLiteral("讲讲")) || low.contains(QStringLiteral("介绍"))
        || low.contains(QStringLiteral("提炼")) || low.contains(QStringLiteral("归纳"))
        || low.contains(QStringLiteral("梳理")) || low.contains(QStringLiteral("罗列"))
        || low.contains(QStringLiteral("盘点"))) {
        cmd.action = QStringLiteral("ask");
        cmd.question = s;
        return cmd;
    }
    // ---- "再生成一次"：延续上一条生成类动作 ----
    static const QStringList kGenerative = {
        QStringLiteral("summary"), QStringLiteral("knowledge_points"),
        QStringLiteral("cards"),   QStringLiteral("mindmap"),
        QStringLiteral("terms_graph"), QStringLiteral("ai_clips")
    };
    if ((low.contains(QStringLiteral("再")) || low.contains(QStringLiteral("重新"))
         || low.contains(QStringLiteral("继续")))
        && kGenerative.contains(lastAction)) {
        cmd.action = lastAction;
        return cmd;
    }
    // ---- 问候/能力咨询 → chat（其余也归 chat：主窗口在线作答或展示能力清单）----
    cmd.action = QStringLiteral("chat");
    return cmd;
}

} // namespace AgentRules

// ==================== KnowledgeAgent ====================

KnowledgeAgent::KnowledgeAgent(QObject *parent) : QObject(parent) { }

KnowledgeAgent::~KnowledgeAgent()
{
    cancel();
}

bool KnowledgeAgent::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void KnowledgeAgent::cancel()
{
    ++m_generation;
    m_busy = false;
    if (m_reply) {
        // postChat 约定：abort 后 ok/fail 均不回调，对象由其内部 finished 钩子释放
        LlmUtils::cancelReply(m_reply);
        m_reply = nullptr;
    }
}

void KnowledgeAgent::resetHistory()
{
    m_history.clear();
    m_lastAction.clear();
}

void KnowledgeAgent::resolveAsync(const AgentContext &ctx, const QString &utterance)
{
    cancel();
    m_busy = true;

    // ---- 0ms 快路径（提速关键）----
    // 本地规则能"明确听懂"的高频指令（生成总结/卡片/导图、搜索、跳转、打开某页…）
    // 直接执行，不等云端往返。matchRule 只在听不懂时返回 chat——此时才值得花
    // 1~3s 让云端理解含糊表达；云端再失败回退本地（capabilityList/离线作答）。
    // 代价：个别歧义句被关键词抢先（如"卡片形式的总结"→cards），换来常用指令零延迟。
    const AgentCommand local = AgentRules::matchRule(utterance, m_lastAction);
    if (local.action != QLatin1String("chat")) {
        m_lastAction = local.action;
        recordHistory(utterance, local);
        m_busy = false;
        emit resolved(local);
        return;
    }

    const int gen = m_generation.load();

    if (!available()) {
        finishWithRules(ctx, utterance); // 无 Key：直接走本地规则（离线兜底）
        return;
    }

    const QString prompt = buildPrompt(ctx, utterance, m_history);
    LlmUtils::ChatParams params;
    params.maxNewTokens = 200; // JSON 很短；非流式输出小，20s 足够
    params.temperature = 0.1;
    params.timeoutMs = 20000; // 快路径兜底后这里只处理含糊表达，超时尽快降级
    params.stream = false;

    m_reply = LlmUtils::postChat(
        prompt, params,
        [this, gen, ctx, utterance](const QString &out) {
            if (gen != m_generation.load())
                return;
            m_reply = nullptr;
            AgentCommand cmd;
            if (AgentRules::parseCommandJson(out, &cmd)) {
                m_lastAction = cmd.action;
                recordHistory(utterance, cmd);
                m_busy = false;
                emit resolved(cmd);
            } else {
                Logger::instance().warn(
                    QStringLiteral("AI 助手：意图 JSON 不可解析，回退离线规则：%1")
                        .arg(out.left(120)));
                finishWithRules(ctx, utterance);
            }
        },
        [this, gen, ctx, utterance](const QString &err) {
            if (gen != m_generation.load())
                return;
            m_reply = nullptr;
            Logger::instance().warn(
                QStringLiteral("AI 助手：云端意图解析失败（%1），回退离线规则").arg(err));
            finishWithRules(ctx, utterance);
        });
    if (!m_reply) { // 请求未发出（配置异常等）——立即回退，绝不让对话悬着
        finishWithRules(ctx, utterance);
    }
}

void KnowledgeAgent::finishWithRules(const AgentContext &ctx, const QString &utterance)
{
    Q_UNUSED(ctx);
    AgentCommand cmd = AgentRules::matchRule(utterance, m_lastAction);
    m_lastAction = cmd.action;
    recordHistory(utterance, cmd);
    m_busy = false;
    emit resolved(cmd);
}

void KnowledgeAgent::recordHistory(const QString &userText, const AgentCommand &cmd)
{
    m_history.append(QStringLiteral("你: %1").arg(userText.left(80)));
    QString brief = cmd.reply.isEmpty() ? agentActionName(cmd.action) : cmd.reply;
    m_history.append(QStringLiteral("助手: %1").arg(brief.left(80)));
    while (m_history.size() > 8)
        m_history.removeFirst();
}

QString KnowledgeAgent::buildPrompt(const AgentContext &ctx, const QString &utterance,
                                    const QStringList &history)
{
    QString ctxBlock;
    if (ctx.videoName.isEmpty()) {
        ctxBlock = QStringLiteral("- 当前没有打开视频");
    } else {
        ctxBlock = QStringLiteral("- 当前视频：《%1》，时长 %2，播放到 %3")
                       .arg(ctx.videoName, fmtClock(ctx.durationMs), fmtClock(ctx.positionMs));
        QString sub;
        if (ctx.cueCount <= 0)
            sub = QStringLiteral("尚未识别");
        else if (ctx.subtitlesComplete)
            sub = QStringLiteral("已识别完整（%1 句）").arg(ctx.cueCount);
        else
            sub = QStringLiteral("识别未完整（已有 %1 句）").arg(ctx.cueCount);
        ctxBlock += QStringLiteral("\n- 字幕：%1").arg(sub);
        ctxBlock += QStringLiteral("\n- 已有内容：总结%1、知识卡片 %2 张、知识点 %3 个、"
                                   "标签 %4 个、思维导图%5")
                        .arg(ctx.hasSummary ? QStringLiteral("√") : QStringLiteral("×"),
                             QString::number(ctx.cardCount), QString::number(ctx.pointCount),
                             QString::number(ctx.clipCount),
                             ctx.hasMindMap ? QStringLiteral("√") : QStringLiteral("×"));
    }

    QString histBlock;
    for (const QString &line : history)
        histBlock += line + QLatin1Char('\n');

    // 提示词：动作表 + 上下文 + 最近对话 + 严格 JSON 输出要求。
    // 参数说明与规则放在动作表里，减少模型发挥空间。
    return QStringLiteral(
               "你是桌面应用「知映」的 AI 助手。知映是一款视频学习播放器，你可以为用户"
               "操作它的知识功能。\n"
               "当前状态：\n%1\n"
               "%2"
               "用户现在说：\"%3\"\n\n"
               "请只输出一个 JSON 对象（禁止多余文字）：\n"
               "{\"action\":\"动作名\",\"params\":{...},\"reply\":\"给用户的一句话中文回执（不超过40字，"
               "说明你要做什么或结果在哪里看）\"}\n\n"
               "可选 action 与 params：\n"
               "- summary：生成内容总结\n"
               "- knowledge_points：抽取知识点\n"
               "- cards：生成知识卡片\n"
               "- mindmap：生成思维导图\n"
               "- generate_doc：生成/更新该视频的知识文档（总结+卡片+知识点+关键画面+导图统一组稿）\n"
               "- quiz：生成自测题；params.count=题数（无则默认8）\n"
               "- keyframes：AI 挑选关键画面（需先有断点）\n"
               "- frame：截取某一时刻画面给用户看；params.time=\"MM:SS\"（用户说\"现在/当前\"则省略，"
               "表示当前播放位置）\n"
               "- ai_clips：AI 自动标签；params.guidance=用户点名的关注点（无则省略）\n"
               "- ask：就视频内容答疑，或按用户要求提炼/罗列全片内容（如「提炼各道题」并逐条"
               "带时间）；params.question=用户的问题原话\n"
               "- search：搜索字幕；params.keyword=搜索词\n"
               "- seek：跳转/快进/倒退播放；params.time=目标时间或进退量（\"HH:MM:SS\"/\"MM:SS\"/"
               "\"N分N秒\"；「快进30秒」给 30秒，「回到开头/跳到片尾」给 开头/结尾）\n"
               "- subtitle：识别字幕（仅当用户目标需要字幕而字幕缺失/未识别，或用户明确要求识别）\n"
               "- open_knowledge：打开某页；params.view=summary|doc|mindmap\n"
               "- maintain：维护已有知识点/卡片；params.target=\"point\"|\"card\"，"
               "params.op=\"add\"|\"delete\"|\"rename\"，point 用 params.term/params.newTerm/"
               "params.aliases(斜杠分隔)/params.time，card 用 params.cardIndex(第N张)或"
               "params.cardTitle\n"
               "- chat：与操作无关的闲聊或用法咨询（params 省略）\n\n"
               "规则：\n"
               "1. 用户在问视频内容本身（什么/为什么/怎么/哪里）→ ask；用户在指挥你做事 → 对应动作。\n"
               "2. 用户要总结/卡片/导图等但字幕尚未识别 → 返回 subtitle，reply 里说明先识别字幕。\n"
               "3. 用户在增删改已有知识点/卡片 → maintain（不重跑生成）。\n"
               "4. \"它/这个/再生成一次\"等指代结合最近对话理解。\n"
               "5. 只输出 JSON，不要 Markdown 代码块。")
               .arg(ctxBlock,
                    histBlock.isEmpty() ? QString() : QStringLiteral("最近对话：\n") + histBlock,
                    utterance);
}

// 云端输出的意图 JSON → 指令（AgentRules 纯函数；类内只做转发调用）
bool AgentRules::parseCommandJson(const QString &out, AgentCommand *cmd)
{
    const int b = out.indexOf(QLatin1Char('{'));
    const int e = out.lastIndexOf(QLatin1Char('}'));
    if (b < 0 || e <= b)
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(out.mid(b, e - b + 1).toUtf8());
    if (!doc.isObject())
        return false;
    const QJsonObject obj = doc.object();
    const QString action = obj.value(QStringLiteral("action")).toString().trimmed();
    if (!knownActions().contains(action))
        return false;
    const QJsonObject params = obj.value(QStringLiteral("params")).toObject();
    cmd->action = action;
    cmd->reply = obj.value(QStringLiteral("reply")).toString().trimmed();
    cmd->question = params.value(QStringLiteral("question")).toString().trimmed();
    cmd->keyword = params.value(QStringLiteral("keyword")).toString().trimmed();
    cmd->guidance = params.value(QStringLiteral("guidance")).toString().trimmed();
    cmd->timeText = params.value(QStringLiteral("time")).toString().trimmed();
    cmd->view = params.value(QStringLiteral("view")).toString().trimmed();
    // 原始 params 整包带上（maintain 等自由参数由执行端解读）
    cmd->params = params.toVariantMap();
    return true;
}
