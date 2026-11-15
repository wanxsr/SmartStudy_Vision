// ===== 知识助手意图引擎：把用户的一句自然语言解析成一个可执行指令 =====
//        云端（glm-4-flash-250414，非流式低温）输出严格 JSON {"action","params","reply"}；
//        0ms 本地规则快路径只承担"高频指令免云端往返"的提速（非断网兜底）——
//        云端失败/超时如实报错（failed 信号），JSON 不可解析纠偏重试一次，仍失败报错
//        （2026-11-15 用户定案：agent 不考虑断网使用）。无 Key 时本地可执行指令
//        （开关/跳转/搜索等）照跑，含糊表达归 chat 由主窗口展示能力清单引导补 Key。
//        本类只做"听懂"不做执行——执行由主窗口按 action 分发到任务队列 / QaAgent /
//        播放器（与既有知识功能同一套入口）。
#ifndef KNOWLEDGEAGENT_H
#define KNOWLEDGEAGENT_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <atomic>

class QNetworkReply;

// 供意图引擎感知的现场状态（主窗口收集；云端提示词与本地规则共用）。
// 双层架构（2026-11-13）：卡片/知识点/导图计数撤除——知识容器收敛为 documents，
// 上下文改为面向源（视频转写 + 文献库）。
struct AgentContext
{
    QString videoName;   // 当前视频文件名（空 = 未打开视频）
    qint64 durationMs = 0;
    qint64 positionMs = 0;
    int cueCount = 0;         // 字幕条数
    bool subtitlesComplete = false; // 识别+优化完毕（SubtitleStore::isComplete）
    bool hasSummary = false;
    int clipCount = 0;
    int literatureCount = 0;      // 当前视频关联的文献数
    bool hasKnowledgeDoc = false; // 是否已有整篇知识文档（generate_doc 产物）
    QString activeLayer;          // "video" | "literature"（活动工作区；材料路由硬约束）
    QString openPaperPath;        // 文献层当前打开文献（空=未打开）
    int openPaperPage = 0;        // 当前阅读页（1-based）
};

// 解析出的一个可执行指令（全部字段对 action 可选；主窗口按 action 取用）
struct AgentCommand
{
    QString action;   // summary / mindmap / terms_graph /
                      // ai_clips / ask / search / seek / subtitle / open_knowledge /
                      // generate_doc / chat / find_papers / compare_papers / unknown
    QString reply;    // 给用户的一句话回执（云端生成；离线时可为空，由主窗口组织）
    QString question; // ask：问题原话
    QString keyword;  // search：搜索词
    QString guidance; // ai_clips：关注点（可空 = 自动按题目/知识点切分）
    QString timeText; // seek："HH:MM:SS"/"MM:SS"/"N分N秒"（含时间词的原句亦可）
    QString view;     // open_knowledge：summary|doc|mindmap|graph
    QVariantMap params; // 云端原始 params（maintain 等自由参数；离线规则路径为空）
};

// 动作中文名（回执/日志用）；未知动作返回原词
QString agentActionName(const QString &action);

// 该动作是否必须先打开视频才能执行（chat/unknown 除外均需要）
bool agentActionNeedsVideo(const QString &action);

// ---------- 离线规则（纯函数，命名空间暴露供离线自测抽取真实实现） ----------
namespace AgentRules {
// 从自由文本里找第一个时间表达并换算毫秒："12:30"→分:秒、"1:02:03"→时:分:秒、
// "N小时N分N秒"/"N分钟"/"N秒"；找不到返回 -1。
qint64 parseTimeTextMs(const QString &text);

// 本地关键词规则：utterance → 指令。lastAction 为上一条指令的 action
//（"再生成一次"延续用）。永不返回空 action；听不懂 → chat（由主窗口决定
// 在线作答还是展示能力清单）。
AgentCommand matchRule(const QString &utterance, const QString &lastAction);

// 云端输出的意图 JSON → 指令：容忍 Markdown 围栏/前后杂文，动作名白名单校验；
// 不可解析/动作名编造返回 false。
bool parseCommandJson(const QString &out, AgentCommand *cmd);

// seek 指令 → 跳转方案（纯函数，供离线自测抽取真实实现）：
// 区分 绝对时刻（"跳到12:30"）/ 相对进退（"快进10秒"是前进 10 秒，不是跳到
// 0:10——旧实现的误读）/ 开头 / 结尾。utterance 用于判语义（快进|倒退|到|
// 开头|片尾…），timeText（云端 params.time）优先参与时间解析；裸"快进/倒退"
// 无时间词时用 stepSec（设置里的 ←/→ 步长）。
struct SeekPlan
{
    enum Kind
    {
        Invalid,  // 没听懂时间 → 回执追问
        Absolute, // 绝对时刻跳转（ms）
        Relative, // 相对当前位置进退（ms=算好的目标，delta 带符号供回执）
        Head,     // 回到开头（ms=0）
        Tail      // 跳到结尾附近（ms=时长-1s）
    };
    Kind kind = Invalid;
    qint64 ms = 0;
    qint64 delta = 0; // Relative 专用：快进为正、倒退为负
};
SeekPlan planSeek(const QString &utterance, const QString &timeText,
                  qint64 positionMs, qint64 durationMs, qint64 stepSec);
} // namespace AgentRules

class KnowledgeAgent : public QObject
{
    Q_OBJECT
public:
    explicit KnowledgeAgent(QObject *parent = nullptr);
    ~KnowledgeAgent() override;

    bool available() const; // 已配在线 Key（云端意图就绪；离线规则永远可用）
    bool busy() const { return m_busy; }

    // 解析用户一句话；结果经 resolved 发出。云端失败自动回退离线规则，
    // 正常情况下必然出结果（failed 仅在意外路径发出）。
    void resolveAsync(const AgentContext &ctx, const QString &utterance);

    // 丢弃在途请求（新一轮提问前 / 关闭对话时调用）；在途回调经代次校验作废
    void cancel();

    // 清空对话历史与"上一动作"（「新对话」用：指代消解从零开始）
    void resetHistory();

signals:
    void resolved(const AgentCommand &cmd);
    void failed(const QString &reason);

private:
    void finishWithRules(const AgentContext &ctx, const QString &utterance);
    void recordHistory(const QString &userText, const AgentCommand &cmd);
    static QString buildPrompt(const AgentContext &ctx, const QString &utterance,
                               const QStringList &history);

    QStringList m_history;      // 最近对话（"你: …"/"助手: …"，保留最后 8 条）
    QString m_lastAction;       // 上一条指令（离线"再生成一次"延续用）
    bool m_busy = false;
    std::atomic<int> m_generation{0};
    int m_parseRetry = 0; // JSON 不可解析的纠偏重试计数（云端语义优先，不回退本地）
    QNetworkReply *m_reply = nullptr;
};

#endif // KNOWLEDGEAGENT_H
