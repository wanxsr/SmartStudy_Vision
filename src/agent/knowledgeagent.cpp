// ===== 知识助手意图引擎实现：云端 JSON 意图 + 离线关键词规则兜底 =====
#include "knowledgeagent.h"

#include "logger.h"
#include "llmutils.h"
#include "settingsdialog.h"

#include <QFileInfo>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>

namespace {

// 云端可输出的动作全集（白名单校验，防模型编造）。
// 双层架构（2026-11-13）：knowledge_points/cards/maintain 撤除——知识容器收敛为
// documents，卡片/知识点不再作为独立对象生成/维护
struct ActionSpec
{
    QString action;
    QString zhName;
    bool needsVideo;
    QString promptLine; // 提示词动作表完整行（含 "- xxx：" 前缀与 params 说明）
};

const QVector<ActionSpec> &actionTable()
{
    static const QVector<ActionSpec> table = {
        { QStringLiteral("summary"), QStringLiteral("内容总结"), true,
          QStringLiteral("- summary：生成内容总结") },
        { QStringLiteral("mindmap"), QStringLiteral("思维导图生成"), true,
          QStringLiteral("- mindmap：生成思维导图") },
        { QStringLiteral("generate_doc"), QStringLiteral("知识文档生成"), true,
          QStringLiteral("- generate_doc：生成/更新该视频的知识文档（总结+标签+关键画面+导图统一组稿）") },
        { QStringLiteral("quiz"), QStringLiteral("自测题生成"), true,
          QStringLiteral("- quiz：生成自测题；params.count=题数（无则默认8）") },
        { QStringLiteral("keyframes"), QStringLiteral("关键画面挑选"), true,
          QStringLiteral("- keyframes：AI 挑选关键画面（需先有断点）") },
        { QStringLiteral("frame"), QStringLiteral("画面截取"), true,
          QStringLiteral("- frame：截取某一时刻画面给用户看；params.time=\"MM:SS\"（用户说\"现在/当前\"则省略，"
                         "表示当前播放位置）") },
        { QStringLiteral("ai_clips"), QStringLiteral("AI 自动标签"), true,
          QStringLiteral("- ai_clips：AI 自动标签；params.guidance=用户点名的关注点（无则省略）") },
        { QStringLiteral("ask"), QStringLiteral("答疑"), true,
          QStringLiteral("- ask：就视频内容答疑，或按用户要求提炼/罗列全片内容（如「提炼各道题」并逐条"
                         "带时间）；params.question=用户的问题原话") },
        { QStringLiteral("search"), QStringLiteral("字幕搜索"), true,
          QStringLiteral("- search：搜索字幕；params.keyword=搜索词") },
        { QStringLiteral("find_papers"), QStringLiteral("文献检索"), false,
          QStringLiteral("- find_papers：联网检索学术文献（Semantic Scholar/arXiv，返回标题/作者/年份/被引数"
                         "/摘要，可一键下载 PDF 入讲义）；params.keyword=检索主题或论文名（用户说「查文献/找论文/"
                         "推荐文献」时用）") },
        { QStringLiteral("compare_papers"), QStringLiteral("文献对比"), false,
          QStringLiteral("- compare_papers：联网获取两篇论文的元数据并对比哪个更精良（依据被引数/发表档次/"
                         "年份/方法）；params.keyword=第一篇论文名，params.question=第二篇论文名") },
        { QStringLiteral("paper_summarize"), QStringLiteral("速读笔记"), false,
          QStringLiteral("- paper_summarize：对文献层正在阅读的文献生成速读笔记（背景/方法/结果/结论）；"
                         "用户在文献层说「速读/总结这篇论文」时用（params 省略）") },
        { QStringLiteral("paper_translate"), QStringLiteral("页翻译"), false,
          QStringLiteral("- paper_translate：把正在阅读的文献当前页翻译成中文（原文/译文对照文档）；"
                         "用户说「翻译这篇/翻译当前页」时用（params 省略）") },
        { QStringLiteral("paper_plot"), QStringLiteral("绘图脚本生成"), false,
          QStringLiteral("- paper_plot：根据正在阅读的文献中的数据/表格生成 Python 绘图脚本并实际执行出图；"
                         "用户在文献层说「把 Table 2 画成柱状图/画个 BLEU 对比折线图/绘图/画图」时用；"
                         "params.requirement=用户的绘图需求原话") },
        { QStringLiteral("paper_references"), QStringLiteral("引用下钻"), false,
          QStringLiteral("- paper_references：拉取正在阅读的文献的参考文献列表（Semantic Scholar，"
                         "标题/年份/被引数，可一键下载入库）；用户在文献层说「这篇的参考文献/"
                         "它引用了谁/下钻引用」时用（params 省略）") },
        { QStringLiteral("translate_subtitles"), QStringLiteral("字幕翻译（双语）"), true,
          QStringLiteral("- translate_subtitles：把当前视频的整片字幕翻译成目标语言（双语字幕，译文写进"
                         "「译文」列，播放时原声+译文双行）；用户说「翻译字幕/把字幕翻译成英文/做成双语"
                         "字幕」时用（params 省略；目标语言取设置）") },
        { QStringLiteral("toggle_denoise"), QStringLiteral("降噪开关"), true,
          QStringLiteral("- toggle_denoise：开/关音频降噪；params.on=目标态（true=开 false=关，省略=切换）；"
                         "用户说「打开降噪/关掉降噪/降噪一下」时用") },
        { QStringLiteral("toggle_enhance"), QStringLiteral("画质增强开关"), true,
          QStringLiteral("- toggle_enhance：开/关画质增强；params.on 同上；用户说「打开画质增强/关掉增强」时用") },
        { QStringLiteral("export_video"), QStringLiteral("导出视频"), true,
          QStringLiteral("- export_video：打开导出视频对话框（烧录字幕/降噪/画质等选项在框内确认）；"
                         "用户说「导出视频/把这个视频导出」时用（params 省略）") },
        { QStringLiteral("add_clip"), QStringLiteral("添加标签"), true,
          QStringLiteral("- add_clip：在当前播放时刻添加一个标签（手动断点，进度条出现标记）；"
                         "params.note=用户附的一句话说明（如「这里讲错了」）；用户说「添加标签/打个标签/"
                         "标记一下这」时用") },
        { QStringLiteral("detect_clips"), QStringLiteral("检测标签"), true,
          QStringLiteral("- detect_clips：对整片字幕做关键词标签检测（段落断点，可反复执行）；"
                         "params.guidance=用户指定的关键词（无则省略=段落空档切分）；用户说「检测标签/"
                         "检测断点」时用") },
        { QStringLiteral("review_papers"), QStringLiteral("多篇综述"), false,
          QStringLiteral("- review_papers：对已入库的多篇文献生成跨篇对比矩阵+综述；params.papers=用户点名的"
                         "篇名（逗号分隔，模糊匹配文献库，2~8 篇）；用户说「综述这几篇/把 A 和 B 做个综述」"
                         "时用") },
        { QStringLiteral("add_papers"), QStringLiteral("添加文献"), false,
          QStringLiteral("- add_papers：打开文件选择导入文献 PDF（自动解析入库）；用户说「添加文献/"
                         "导入几篇论文 PDF」时用（params 省略）") },
        { QStringLiteral("translate_whole"), QStringLiteral("整篇翻译"), false,
          QStringLiteral("- translate_whole：把正在阅读的文献整篇逐页翻译成中文（术语表跨页一致，"
                         "原文/译文对照文档入知识库）；用户说「整篇翻译/全文翻译这篇」时用（params 省略）") },
        { QStringLiteral("search_papers"), QStringLiteral("文献全文检索"), false,
          QStringLiteral("- search_papers：在已入库的全部文献里做全文检索（命中页+片段，可点跳页）；"
                         "用户说「在文献里搜 X/文献里哪篇讲了 X/检索文献内容」时用；"
                         "params.keyword=检索词") },
        { QStringLiteral("open_video"), QStringLiteral("打开视频"), false,
          QStringLiteral("- open_video：打开一个视频；params.name=视频名片段（模糊匹配课程列表；省略=打开"
                         "最近播放的第一个）；用户说「打开 xx 那个视频/继续看 xx」时用") },
        { QStringLiteral("seek"), QStringLiteral("跳转播放"), true,
          QStringLiteral("- seek：跳转/快进/倒退播放；params.time=目标时间或进退量（\"HH:MM:SS\"/\"MM:SS\"/"
                         "\"N分N秒\"；「快进30秒」给 30秒，「回到开头/跳到片尾」给 开头/结尾）") },
        { QStringLiteral("subtitle"), QStringLiteral("识别字幕"), true,
          QStringLiteral("- subtitle：识别字幕（仅当用户目标需要字幕而字幕缺失/未识别，或用户明确要求识别）") },
        { QStringLiteral("open_knowledge"), QStringLiteral("打开知识中心"), true,
          QStringLiteral("- open_knowledge：打开知识库/思维导图；params.view=summary|doc|mindmap") },
        { QStringLiteral("chat"), QStringLiteral("对话"), false,
          QStringLiteral("- chat：与操作无关的闲聊或用法咨询（params 省略）") },
    };
    return table;
}

const ActionSpec *findActionSpec(const QString &action)
{
    for (const ActionSpec &s : actionTable())
        if (s.action == action)
            return &s;
    return nullptr;
}


const QSet<QString> &knownActions()
{
    // 动作元数据单源表生成（2026-11-16 重构：加手只写一行 ActionSpec）
    static const QSet<QString> set = [] {
        QSet<QString> s;
        for (const ActionSpec &spec : actionTable())
            s.insert(spec.action);
        return s;
    }();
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

// 文献语境词（"查文献/找论文/文献综述"）：命中才算文献意图——防止"帮我找一下课件"
// 这类误伤。arXiv 用户常直接打英文。
bool mentionsPaper(const QString &low)
{
    static const QStringList words = {
        QStringLiteral("文献"), QStringLiteral("论文"), QStringLiteral("arxiv"),
        QStringLiteral("文献综述"), QStringLiteral("paper"), QStringLiteral("preprint")
    };
    for (const QString &w : words)
        if (low.contains(w))
            return true;
    return false;
}

// 含英文专有名词（"对比 Attention 和 BERT"这类句子里未必有"论文/文献"字样）
bool hasEnglishWord(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("[a-zA-Z]{2,}"));
    return re.match(s).hasMatch();
}

// 对比意图：从原话拆出两篇论文的名称（"A 和 B 哪个更精良"→ (A, B)）。
// 连接符顺序尝试：和/与/跟/vs(不分大小写)/-versus-/、/，；两侧剥掉动词引导与
// "哪个更精良/谁更强/的区别"类后缀。拆不出两段返回 (原句清理, 空)——执行端按
// "只有一篇"报错引导。对比词（比较/对比/区别/哪个好）由 matchRule 判定。
QPair<QString, QString> splitCompareSubjects(const QString &s)
{
    static const QRegularExpression lead(QStringLiteral(
        "^\\s*(?:帮我|请您?|麻烦|给我|帮忙|劳驾)?\\s*"
        "(?:对比一下|对比比较|对比|比较一下|比较|分析一下|分析)\\s*"
        "(?:一下|这两篇|这两份|这两|两篇|下)?\\s*"));
    QString body = s;
    body.remove(lead);
    static const QRegularExpression tail(QStringLiteral(
        "(?:哪个更\\S{0,4}|谁更\\S{0,4}|哪个好|谁好|的区别|区别是什么|的优劣|的差别|"
        "哪个\\S{0,3}精良|更精良|更有价值|更值得读)+[\\s，。,.！!？?；;：:]*$"));
    body.remove(tail);
    body = body.trimmed();
    if (body.isEmpty())
        return { QString(), QString() };
    for (const QString &sep : { QStringLiteral(" vs "), QStringLiteral(" VS "),
                                QStringLiteral("Vs "), QStringLiteral("和"), QStringLiteral("与"),
                                QStringLiteral("跟"), QStringLiteral("、"), QStringLiteral("，"),
                                QStringLiteral(","), QStringLiteral(" Versus "),
                                QStringLiteral(" versus ") }) {
        const int pos = body.indexOf(sep, Qt::CaseInsensitive);
        if (pos <= 0 || pos + sep.size() >= body.size())
            continue;
        const QString a = body.left(pos).trimmed();
        const QString b = body.mid(pos + sep.size()).trimmed();
        if (!a.isEmpty() && !b.isEmpty())
            return { a, b };
    }
    return { body, QString() };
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
    // 动作元数据单源表生成（查表，miss 原样返回）
    if (const ActionSpec *spec = findActionSpec(action))
        return spec->zhName;
    return action;
}

bool agentActionNeedsVideo(const QString &action)
{
    // 动作元数据单源表生成（查表 needsVideo 字段；unknown 兜底视为需要视频，
    // 由 dispatch 的能力清单兜底处理）
    if (action == QLatin1String("unknown"))
        return true;
    if (const ActionSpec *spec = findActionSpec(action))
        return spec->needsVideo;
    return true;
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
    // ---- 思维导图 ----
    if (low.contains(QStringLiteral("导图"))) {
        cmd.action = QStringLiteral("mindmap");
        return cmd;
    }
    // ---- 文献层深读（翻译/速读：需论文语境词或英文专有名词；先于总结/答疑判）----
    if (low.contains(QStringLiteral("翻译"))
        && (mentionsPaper(low) || hasEnglishWord(s))) {
        cmd.action = QStringLiteral("paper_translate");
        cmd.keyword = s;
        return cmd;
    }
    if ((low.contains(QStringLiteral("速读"))
         || (low.contains(QStringLiteral("这篇")) || low.contains(QStringLiteral("本文"))
             || low.contains(QStringLiteral("当前论文"))))
        && mentionsPaper(low)) {
        cmd.action = QStringLiteral("paper_summarize");
        cmd.keyword = s;
        return cmd;
    }
    // ---- 文献绘图（赛题"代码与绘图脚本生成"）：明确的绘图动词/图表名词 ----
    // 注：先于视频侧"总结/答疑"判；dispatch 侧校验文献已打开（否则报可行动指引）
    if ((low.contains(QStringLiteral("画")) || low.contains(QStringLiteral("绘"))
         || low.contains(QStringLiteral("柱状图")) || low.contains(QStringLiteral("折线图"))
         || low.contains(QStringLiteral("饼图")) || low.contains(QStringLiteral("曲线图"))
         || low.contains(QStringLiteral("图表")) || low.contains(QStringLiteral("plot")))
        && (low.contains(QStringLiteral("表")) || low.contains(QStringLiteral("数据"))
            || low.contains(QStringLiteral("论文")) || low.contains(QStringLiteral("文献"))
            || low.contains(QStringLiteral("对比")) || low.contains(QStringLiteral("column"))
            || low.contains(QStringLiteral("table")) || low.contains(QStringLiteral("figure"))
            || mentionsPaper(low))) {
        cmd.action = QStringLiteral("paper_plot");
        cmd.keyword = s; // 绘图需求原话（提示词做需求理解）
        return cmd;
    }
    // ---- "agent 的手"（2026-11-15 按钮能力对话化；顺序敏感处先于宽词分支）----
    // 字幕翻译（先于文献翻译分支：paper_translate 要求 mentionsPaper 语境）
    if (low.contains(QStringLiteral("翻译")) && low.contains(QStringLiteral("字幕"))) {
        cmd.action = QStringLiteral("translate_subtitles");
        return cmd;
    }
    // 多篇综述（文献域；先于"总结"分支——"做个综述"含综述词不含总结词，无冲突，早判更稳）
    if (low.contains(QStringLiteral("综述")) && !mentionsPaper(low)) {
        cmd.action = QStringLiteral("review_papers");
        cmd.keyword = s; // 用户点名的篇名原文（dispatch 模糊匹配文献库）
        return cmd;
    }
    // 整篇翻译（P1；先于单页翻译/字幕翻译——"整篇/全文"修饰词决定粒度）
    if ((low.contains(QStringLiteral("整篇翻译")) || low.contains(QStringLiteral("全文翻译")))
        && (mentionsPaper(low) || low.contains(QStringLiteral("整篇"))
            || low.contains(QStringLiteral("全文")))) {
        cmd.action = QStringLiteral("translate_whole");
        return cmd;
    }
    // 引用下钻（文献域；"参考文献/引用了谁"特异性足够，先于 ask 宽分支）
    if (low.contains(QStringLiteral("参考文献")) || low.contains(QStringLiteral("引用了谁"))
        || (low.contains(QStringLiteral("引用")) && mentionsPaper(low))) {
        cmd.action = QStringLiteral("paper_references");
        return cmd;
    }
    // 添加文献 PDF（"导入文献/添加论文"——先于"论文"相关宽分支）
    if ((low.contains(QStringLiteral("添加")) || low.contains(QStringLiteral("导入")))
        && (low.contains(QStringLiteral("文献")) || low.contains(QStringLiteral("论文 pdf"))
            || low.contains(QStringLiteral("论文pdf")))) {
        cmd.action = QStringLiteral("add_papers");
        return cmd;
    }
    // 文献全文检索（FTS5，"在文献里搜 X/文献里哪篇讲了 X"）
    if ((low.contains(QStringLiteral("文献")) || low.contains(QStringLiteral("论文")))
        && (low.contains(QStringLiteral("里搜")) || low.contains(QStringLiteral("里找"))
            || low.contains(QStringLiteral("里讲了")) || low.contains(QStringLiteral("全文检索"))
            || low.contains(QStringLiteral("检索文献内容")))) {
        cmd.action = QStringLiteral("search_papers");
        cmd.keyword = extractSearchKeyword(s);
        return cmd;
    }
    // 打开视频（"打开 xx 视频/继续看 xx"——先于通用 seek）
    if (low.contains(QStringLiteral("视频"))
        && (low.contains(QStringLiteral("打开")) || low.contains(QStringLiteral("继续看"))
            || low.contains(QStringLiteral("看那个")) || low.contains(QStringLiteral("播放那个")))) {
        cmd.action = QStringLiteral("open_video");
        cmd.keyword = s;
        return cmd;
    }
    // 添加标签（手动断点；先于"标签"→ai_clips 宽分支：明确"添加/打个"是手动）
    if (low.contains(QStringLiteral("标签"))
        && (low.contains(QStringLiteral("添加")) || low.contains(QStringLiteral("打个"))
            || low.contains(QStringLiteral("加个")) || low.contains(QStringLiteral("标记")))) {
        cmd.action = QStringLiteral("add_clip");
        cmd.guidance = extractGuidance(s);
        return cmd;
    }
    // 检测标签/断点（整片检测；先于"标签/断点"→ai_clips 宽分支：明确"检测"是批量）
    if (low.contains(QStringLiteral("标签")) && low.contains(QStringLiteral("检测"))) {
        cmd.action = QStringLiteral("detect_clips");
        cmd.guidance = extractGuidance(s);
        return cmd;
    }
    if (low.contains(QStringLiteral("断点")) && low.contains(QStringLiteral("检测"))) {
        cmd.action = QStringLiteral("detect_clips");
        cmd.guidance = extractGuidance(s);
        return cmd;
    }
    // 降噪 / 画质增强开关
    if (low.contains(QStringLiteral("降噪"))) {
        cmd.action = QStringLiteral("toggle_denoise");
        cmd.view = low.contains(QStringLiteral("打开")) || low.contains(QStringLiteral("开启"))
                       ? QStringLiteral("on")
                       : low.contains(QStringLiteral("关闭")) || low.contains(QStringLiteral("关掉"))
                             ? QStringLiteral("off")
                             : QString(); // 空=切换
        return cmd;
    }
    if (low.contains(QStringLiteral("画质增强")) || low.contains(QStringLiteral("增强画质"))) {
        cmd.action = QStringLiteral("toggle_enhance");
        cmd.view = low.contains(QStringLiteral("打开")) || low.contains(QStringLiteral("开启"))
                       ? QStringLiteral("on")
                       : low.contains(QStringLiteral("关闭")) || low.contains(QStringLiteral("关掉"))
                             ? QStringLiteral("off")
                             : QString();
        return cmd;
    }
    // 导出视频
    if (low.contains(QStringLiteral("导出"))) {
        cmd.action = QStringLiteral("export_video");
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
    // ---- 文献检索 / 对比（必须在 ask 之前：含"论文/文献"的问句会被 ask 抢走）----
    // "对比 A 和 B"类先于"查文献"判定。触发条件=对比动词 + （论文语境词 ∨ 含英文
    // 专有名词——"对比 Attention 和 BERT"这类句子里没有"论文/文献"字样，
    // 演示实测漏判落到 chat，故补英文词分支）
    static const QRegularExpression englishWord(QStringLiteral("[a-zA-Z]{2,}"));
    const bool compareVerb = low.contains(QStringLiteral("比较")) || low.contains(QStringLiteral("对比"))
                             || low.contains(QStringLiteral("区别")) || low.contains(QStringLiteral("哪个好"))
                             || low.contains(QStringLiteral("哪个更")) || low.contains(QStringLiteral("谁更"))
                             || low.contains(QStringLiteral("孰优")) || low.contains(QStringLiteral("优劣"))
                             || low.contains(QStringLiteral("精良"));
    if (compareVerb && (mentionsPaper(low) || englishWord.match(s).hasMatch())) {
        const auto two = splitCompareSubjects(s);
        if (!two.second.isEmpty()) {
            cmd.action = QStringLiteral("compare_papers");
            cmd.keyword = two.first;    // 文献 A（复用 keyword 承载）
            cmd.question = two.second;  // 文献 B（复用 question 承载——ask 已在此前被拦截）
            return cmd;
        }
        // 拆不出两篇：仍交给云端解析（模型可以补全/追问），不本地硬拆
    }
    if (mentionsPaper(low)
        && (searchVerb || low.contains(QStringLiteral("推荐")) || low.contains(QStringLiteral("查"))
            || low.contains(QStringLiteral("看看")) || low.contains(QStringLiteral("了解")))) {
        QString kw = extractSearchKeyword(s);
        // "帮我查一下 transformer 相关的论文"抽完带"相关的论文"尾巴——直接拼进
        // arXiv 查询词会污染检索（演示实测），剥掉量词与论文语境尾缀；
        // "推荐几篇目标检测方向的文献"类句子剥完带"推荐几篇"头部——同样剥掉
        static const QRegularExpression paperTail(
            QStringLiteral("(?:相关|领域|方向)?的?(?:几篇|一些|几份)?"
                           "(?:论文|文献|文章|paper|papers|资料)[\\s，。,.！!？?]*$"),
            QRegularExpression::CaseInsensitiveOption);
        kw.remove(paperTail);
        static const QRegularExpression paperLead(
            QStringLiteral("^\\s*(?:帮我|请您?|麻烦|给我|帮忙)?\\s*"
                           "(?:推荐一下|推荐|介绍几篇|介绍)(?:几篇|一些|几份|下|一下)?\\s*"));
        kw.remove(paperLead);
        kw = kw.trimmed();
        // "文献综述/相关的文献"这类句子抽完可能剩泛词：取"关于/讲到 X"补抓
        if (kw.isEmpty() || kw == QStringLiteral("文献") || kw == QStringLiteral("论文")
            || kw == QStringLiteral("papers")) {
            static const QRegularExpression aboutPat(
                QStringLiteral("(?:关于|讲到|涉及|提到的?|领域|方向)\\s*([^，。,.?!？]{1,40})"));
            const auto m = aboutPat.match(s);
            if (m.hasMatch())
                kw = m.captured(1).trimmed();
        }
        if (!kw.isEmpty()) {
            cmd.action = QStringLiteral("find_papers");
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
        QStringLiteral("summary"),  QStringLiteral("mindmap"),
        QStringLiteral("ai_clips"), QStringLiteral("find_papers"),
        QStringLiteral("compare_papers")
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

// ---- 动作元数据单源表（2026-11-16 架构重构："agent 的手"的单一事实源）----
// 此前加一只手要改 4 处散写（knownActions / agentActionName / needsVideo / 提示词动作表），
// 全部由本表生成——加手只写一行 ActionSpec。matchRule 的词面逻辑保持手写（快路径
// 含提取器等特例），但词面命中目标仍以本表为准。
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
        finishWithRules(ctx, utterance); // 无 Key：本地可执行指令照跑（开关/跳转/搜索等），
        return;                          // 含糊表达归 chat → 主窗口展示能力清单引导补 Key
    }

    const QString prompt = buildPrompt(ctx, utterance, m_history);
    LlmUtils::ChatParams params;
    params.maxNewTokens = 200; // JSON 很短；非流式输出小，20s 足够
    params.temperature = 0.1;
    params.timeoutMs = 20000; // 快路径兜底后这里只处理含糊表达，超时尽快降级
    params.stream = false;
    m_parseRetry = 0; // JSON 不可解析的纠偏重试计数（本代次内至多一次）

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
            } else if (m_parseRetry++ == 0) {
                // 模型输出格式偶发漂移：纠偏重试一次（云端语义优先，不回退本地）
                Logger::instance().warn(
                    QStringLiteral("AI 助手：意图 JSON 不可解析，重试一次：%1").arg(out.left(120)));
                resolveAsync(ctx, utterance);
            } else {
                Logger::instance().warn(QStringLiteral("AI 助手：意图 JSON 两次不可解析"));
                m_busy = false;
                emit failed(QStringLiteral("模型输出格式异常，请重试或换个说法"));
            }
        },
        [this, gen, utterance](const QString &err) {
            if (gen != m_generation.load())
                return;
            m_reply = nullptr;
            // 断网/网络失败/超时不再回退本地规则（2026-11-15 用户定案：agent 不考虑
            // 断网使用）——明确报错，可行动指引
            Logger::instance().warn(
                QStringLiteral("AI 助手：云端意图解析失败（%1），如实报错").arg(err));
            m_busy = false;
            emit failed(QStringLiteral("%1。请检查网络与 设置 → 在线 API 的 Key")
                                   .arg(err));
        });
    if (!m_reply) { // 请求未发出（配置异常等）——立即报错，绝不让对话悬着
        m_busy = false;
        emit failed(QStringLiteral("在线请求未能发出，请检查网络与 API 配置"));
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
    ctxBlock += QStringLiteral("- 当前层：%1\n")
                    .arg(ctx.activeLayer == QLatin1String("literature")
                             ? QStringLiteral("文献层（文献/文档域）")
                             : QStringLiteral("视频层（视频域）"));
    if (!ctx.openPaperPath.isEmpty())
        ctxBlock += QStringLiteral("- 正在阅读文献：《%1》第 %2 页\n")
                        .arg(QFileInfo(ctx.openPaperPath).completeBaseName(),
                             QString::number(ctx.openPaperPage));
    if (ctx.videoName.isEmpty()) {
        ctxBlock += QStringLiteral("- 当前没有打开视频");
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
        ctxBlock += QStringLiteral("\n- 已有内容：总结%1、标签 %2 个、知识文档%3、文献 %4 份")
                        .arg(ctx.hasSummary ? QStringLiteral("√") : QStringLiteral("×"),
                             QString::number(ctx.clipCount),
                             ctx.hasKnowledgeDoc ? QStringLiteral("√") : QStringLiteral("×"),
                             QString::number(ctx.literatureCount));
    }

    QString histBlock;
    for (const QString &line : history)
        histBlock += line + QLatin1Char('\n');

    // 动作表段由元数据单源表拼装（2026-11-16 重构：提示词动作描述与代码口径同源，
    // 加手只写 ActionSpec 一行——提示词/knownActions/名称/needsVideo 四处自动跟随）
    QString actionsBlock;
    for (const ActionSpec &spec : actionTable())
        actionsBlock += spec.promptLine + QLatin1Char('\n');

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
               "可选 action 与 params：\n%4\n\n"
               "规则：\n"
               "1. 用户在问视频内容本身（什么/为什么/怎么/哪里）→ ask；用户在指挥你做事 → 对应动作。\n"
               "1b. 用户要查/找/推荐学术文献 → find_papers；用户要比较两篇论文/文献哪个更好 → "
               "compare_papers（两篇名称分别给 keyword 和 question）。\n"
               "1c. 当前层=文献层且正在阅读文献时，「速读/总结这篇」→ paper_summarize，"
               "「翻译这篇/翻译当前页」→ paper_translate。\n"
               "2. 用户要总结/导图等但字幕尚未识别 → 返回 subtitle，reply 里说明先识别字幕。\n"
               "3. 生成类产物会自动存入知识库，回执可提示「完成后知识库自动更新」。\n"
               "4. \"它/这个/再生成一次\"等指代结合最近对话理解。\n"
               "5. 只输出 JSON，不要 Markdown 代码块。")
               .arg(ctxBlock,
                    histBlock.isEmpty() ? QString() : QStringLiteral("最近对话：\n") + histBlock,
                    utterance, actionsBlock);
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
