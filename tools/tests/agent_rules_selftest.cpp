// ===== AI 助手意图引擎自测（离线 harness，qt 网络部分不参与）=====
// 校验对象：从 src/agent/knowledgeagent.cpp 抽出的真实实现（见 gen_agent_rules.sh）：
//   · AgentRules::parseTimeTextMs —— 时间表达 → 毫秒
//   · AgentRules::matchRule      —— 离线关键词规则 → 指令
//   · AgentRules::parseCommandJson —— 云端 JSON 输出 → 指令（含围栏/垃圾输入）
#include <cstdio>

#include "knowledgeagent.h"
#include "agent_rules_inline.h"

static int g_fail = 0;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (cond) {                                                          \
            std::printf("  [OK] %s\n", msg);                                 \
        } else {                                                             \
            std::printf("  [FAIL] %s\n", msg);                               \
            ++g_fail;                                                        \
        }                                                                    \
    } while (0)

static void testParseTime()
{
    std::printf("== parseTimeTextMs ==\n");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("12:30")) == 750000, "12:30 → 12分30秒");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("1:02:03")) == 3723000, "1:02:03 → 1小时2分3秒");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("第10分钟")) == 600000, "第10分钟");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("1分30秒")) == 90000, "1分30秒");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("45秒")) == 45000, "45秒");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("2小时3分")) == 7380000, "2小时3分");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("跳到12:30再说")) == 750000,
          "嵌在句中的 12:30");
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("没有时间表达")) == -1, "无时间 → -1");
    // 全角冒号
    CHECK(AgentRules::parseTimeTextMs(QStringLiteral("12：30")) == 750000, "全角冒号 12：30");
}

static void testMatchRule()
{
    std::printf("== AgentRules::matchRule ==\n");
    auto act = [](const QString &s, const QString &last = QString()) {
        return AgentRules::matchRule(s, last).action;
    };
    CHECK(act(QStringLiteral("帮我生成内容总结")) == QLatin1String("summary"), "生成内容总结→summary");
    CHECK(act(QStringLiteral("总结一下这节课")) == QLatin1String("summary"), "总结一下→summary");
    CHECK(act(QStringLiteral("生成知识卡片")) == QLatin1String("cards"), "生成知识卡片→cards");
    CHECK(act(QStringLiteral("帮我抽取知识点")) == QLatin1String("knowledge_points"),
          "抽取知识点→knowledge_points");
    CHECK(act(QStringLiteral("生成思维导图")) == QLatin1String("mindmap"), "生成思维导图→mindmap");
    CHECK(act(QStringLiteral("帮我做一张复习卡片")) == QLatin1String("cards"), "复习卡片→cards");
    CHECK(act(QStringLiteral("刷新术语网")) == QLatin1String("terms_graph"), "刷新术语网→terms_graph");

    // AI 断点：关注点抽取（"讲到 X 的" → X）
    const AgentCommand clip = AgentRules::matchRule(
        QStringLiteral("把讲到栈和队列的地方标成断点"), QString());
    CHECK(clip.action == QLatin1String("ai_clips"), "讲到…标成断点→ai_clips");
    CHECK(clip.guidance == QStringLiteral("栈和队列"), "关注点=栈和队列");

    // 搜索
    const AgentCommand search = AgentRules::matchRule(
        QStringLiteral("帮我搜一下二叉树的遍历"), QString());
    CHECK(search.action == QLatin1String("search"), "搜一下…→search");
    CHECK(search.keyword == QStringLiteral("二叉树的遍历"), "搜索词剥离动词引导");
    const AgentCommand jumpTopic = AgentRules::matchRule(
        QStringLiteral("跳到讲到栈的地方"), QString());
    CHECK(jumpTopic.action == QLatin1String("search"), "跳到讲到X的地方→search");
    CHECK(jumpTopic.keyword == QStringLiteral("栈"), "话题词去掉「的地方」尾巴");

    // 跳转
    CHECK(act(QStringLiteral("跳到12:30")) == QLatin1String("seek"), "跳到12:30→seek");
    CHECK(act(QStringLiteral("回到第10分钟")) == QLatin1String("seek"), "回到第10分钟→seek");
    CHECK(act(QStringLiteral("快进10秒")) == QLatin1String("seek"), "快进10秒→seek");
    CHECK(act(QStringLiteral("倒退一点")) == QLatin1String("seek"), "倒退一点→seek（裸快进/倒退也接）");
    CHECK(act(QStringLiteral("回到开头")) == QLatin1String("seek"), "回到开头→seek");
    CHECK(act(QStringLiteral("跳到片尾")) == QLatin1String("seek"), "跳到片尾→seek");
    CHECK(act(QStringLiteral("往回看，之前讲过栈吗")) == QLatin1String("ask"),
          "往回看…→ask（相对动词带「到」以外的口语不误触 seek）");

    // 答疑
    CHECK(act(QStringLiteral("什么是二叉树的遍历？")) == QLatin1String("ask"), "问句→ask");
    CHECK(act(QStringLiteral("快进和倍速有什么区别")) == QLatin1String("ask"), "什么区别→ask");
    // 提炼/罗列类 → ask（答疑管线的"通览提炼"模式：逐条带时间、收尾就地配图）
    CHECK(act(QStringLiteral("帮我提炼一下这个视频中的各个题")) == QLatin1String("ask"),
          "提炼各题→ask");
    CHECK(act(QStringLiteral("梳理一下这节课的内容")) == QLatin1String("ask"), "梳理→ask");

    // 字幕/知识中心
    CHECK(act(QStringLiteral("先识别字幕")) == QLatin1String("subtitle"), "识别字幕→subtitle");
    const AgentCommand open = AgentRules::matchRule(
        QStringLiteral("打开知识中心看看导图"), QString());
    CHECK(open.action == QLatin1String("open_knowledge"), "打开知识中心→open_knowledge");
    CHECK(open.view == QLatin1String("mindmap"), "看看导图→mindmap 页");

    // 指代延续
    CHECK(act(QStringLiteral("再生成一次"), QLatin1String("summary")) == QLatin1String("summary"),
          "再生成一次→延续上一动作");

    // 知识文档 + 维护动词防误触发（编辑指令放行给云端解析 maintain）
    CHECK(act(QStringLiteral("生成知识文档")) == QLatin1String("generate_doc"),
          "生成知识文档→generate_doc");
    CHECK(act(QStringLiteral("帮我把内容整理成文档")) == QLatin1String("generate_doc"),
          "整理成文档→generate_doc");
    CHECK(act(QStringLiteral("删掉第三张卡片")) == QLatin1String("chat"),
          "删卡片→放行云端（不误触发卡片重生成）");
    CHECK(act(QStringLiteral("新增知识点：递归")) == QLatin1String("chat"),
          "新增知识点→放行云端（不误触发知识点重抽取）");
    CHECK(act(QStringLiteral("刷新术语网")) == QLatin1String("terms_graph"),
          "术语网→terms_graph（dispatch 优雅下线回执）");

    // 自测题 / 关键画面（学习辅助新动作）
    CHECK(act(QStringLiteral("出题考考我")) == QLatin1String("quiz"), "考考我→quiz");
    CHECK(act(QStringLiteral("出10道自测题")) == QLatin1String("quiz"), "自测题→quiz");
    CHECK(act(QStringLiteral("来一套练习题")) == QLatin1String("quiz"), "练习题→quiz");
    CHECK(act(QStringLiteral("帮我挑几张关键画面")) == QLatin1String("keyframes"),
          "关键画面→keyframes");
    CHECK(act(QStringLiteral("给这门课配图")) == QLatin1String("keyframes"), "配图→keyframes");

    // 画面截取（对话嵌帧；在关键画面规则之后判——"挑关键画面"不被吃掉）
    CHECK(act(QStringLiteral("看一下12:30的画面")) == QLatin1String("frame"), "看12:30的画面→frame");
    CHECK(act(QStringLiteral("截个图")) == QLatin1String("frame"), "截图→frame");
    CHECK(act(QStringLiteral("现在的画面是什么样的")) == QLatin1String("frame"), "现在的画面→frame");
    CHECK(act(QStringLiteral("这一帧讲的是什么")) == QLatin1String("frame"), "这一帧→frame");

    // 复合句防误触发：生成需求 + 截图愿望 → 生成规则优先（不截单帧片头）
    CHECK(act(QStringLiteral("重新生成总结，我要对题目的截图")) == QLatin1String("summary"),
          "重新生成总结+截图→summary（带画面总结，不误触 frame）");
    CHECK(act(QStringLiteral("出10道题，最好配上截图")) == QLatin1String("quiz"),
          "出题+截图→quiz");

    // 听不懂 → chat（主窗口决定在线作答或能力清单）
    CHECK(act(QStringLiteral("你好呀")) == QLatin1String("chat"), "问候→chat");
}

static void testParseJson()
{
    std::printf("== AgentRules::parseCommandJson ==\n");
    AgentCommand cmd;
    CHECK(AgentRules::parseCommandJson(
              QStringLiteral("{\"action\":\"summary\",\"params\":{},\"reply\":\"好的，开始总结\"}"),
              &cmd),
          "裸 JSON 可解析");
    CHECK(cmd.action == QLatin1String("summary") && cmd.reply == QStringLiteral("好的，开始总结"),
          "action/reply 取值正确");

    CHECK(AgentRules::parseCommandJson(
              QStringLiteral(
                  "```json\n{\"action\":\"seek\",\"params\":{\"time\":\"12:30\"},\"reply\":\"\"}\n```"),
              &cmd),
          "Markdown 围栏内 JSON 可解析");
    CHECK(cmd.action == QLatin1String("seek") && cmd.timeText == QStringLiteral("12:30"),
          "time 参数取出");

    CHECK(AgentRules::parseCommandJson(
              QStringLiteral(
                  "{\"action\":\"ai_clips\",\"params\":{\"guidance\":\"栈 队列\"},\"reply\":\"好的\"}"),
              &cmd),
          "ai_clips 可解析");
    CHECK(cmd.guidance == QStringLiteral("栈 队列"), "guidance 取出");

    CHECK(!AgentRules::parseCommandJson(QStringLiteral("这不是 JSON"), &cmd), "纯文本拒绝");
    CHECK(!AgentRules::parseCommandJson(
              QStringLiteral("{\"action\":\"fly_to_moon\",\"params\":{}}"), &cmd),
          "编造的动作名拒绝");
}

static void testPlanSeek()
{
    std::printf("== AgentRules::planSeek ==\n");
    using AgentRules::planSeek;
    using Kind = AgentRules::SeekPlan::Kind;
    // 相对进退：旧实现把"快进10秒"当"跳到 0:10"（用户报时间问题的主因）
    const auto fwd10 = planSeek(QStringLiteral("快进10秒"), QString(), 100000, 946000, 10);
    CHECK(fwd10.kind == Kind::Relative && fwd10.ms == 110000 && fwd10.delta == 10000,
          "快进10秒→当前位置+10s");
    const auto back30 = planSeek(QStringLiteral("倒退30秒"), QString(), 100000, 946000, 10);
    CHECK(back30.kind == Kind::Relative && back30.ms == 70000 && back30.delta == -30000,
          "倒退30秒→当前位置-30s");
    const auto bare = planSeek(QStringLiteral("快进"), QString(), 100000, 946000, 10);
    CHECK(bare.kind == Kind::Relative && bare.ms == 110000, "裸快进→按设置步长10s");
    const auto bareBack = planSeek(QStringLiteral("倒退一点"), QString(), 8000, 946000, 10);
    CHECK(bareBack.kind == Kind::Relative && bareBack.ms == 0, "开头附近倒退→夹到0");
    // "到"字是相对/绝对的分界
    const auto absTo = planSeek(QStringLiteral("快进到1:00"), QString(), 100000, 946000, 10);
    CHECK(absTo.kind == Kind::Absolute && absTo.ms == 60000, "快进到1:00→绝对60s");
    // 开头 / 结尾
    const auto head = planSeek(QStringLiteral("回到开头"), QString(), 100000, 946000, 10);
    CHECK(head.kind == Kind::Head && head.ms == 0, "回到开头→Head");
    const auto tail = planSeek(QStringLiteral("跳到片尾"), QString(), 0, 946000, 10);
    CHECK(tail.kind == Kind::Tail && tail.ms == 945000, "跳到片尾→时长-1s");
    // 绝对时刻：timeText（云端 params.time）优先于原话
    const auto abs = planSeek(QStringLiteral("跳到12:30"), QStringLiteral("12:30"), 0, 946000, 10);
    CHECK(abs.kind == Kind::Absolute && abs.ms == 750000, "跳到12:30→绝对750s");
    // 听不懂 → Invalid（回执追问而不是乱跳）
    const auto bad = planSeek(QStringLiteral("跳一下"), QString(), 100000, 946000, 10);
    CHECK(bad.kind == Kind::Invalid, "无时间词的跳→Invalid");
}

int main()
{
    testParseTime();
    testMatchRule();
    testPlanSeek();
    testParseJson();
    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 个用例失败\n", g_fail);
    return 1;
}
