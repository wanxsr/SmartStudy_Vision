// GENERATED from src/agent/knowledgeagent.cpp — do not edit
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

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
} // namespace AgentRules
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
