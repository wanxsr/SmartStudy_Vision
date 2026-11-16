// 窗口边界劈句合并自测（非产品代码）：验证 mergeBoundaryCues 的判定与合并。
// 直接包含真实的 src/subtitle/subtitletypes.h（header-only），无需抽取。
// 覆盖：跨界同句合并、完全包含、无重叠、相邻句不并、单字重叠不并、
// 顺序守卫、关键词并集去重、空文本、最大重叠。
// 用法见 tools/boundary_merge_selftest.sh
#include "../../src/subtitle/subtitletypes.h"

#include <cstdio>

static int g_fail = 0;

static void checkMerge(const char *name, bool merged, const Subtitle::Cue &got,
                       const char *wantText, qint64 wantStart, qint64 wantEnd)
{
    const bool ok = merged && got.text == QString::fromUtf8(wantText)
                    && got.start == wantStart && got.end == wantEnd;
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        if (!merged)
            std::printf("       未合并（期望合并）\n");
        else
            std::printf("       got : [%lld,%lld] %s\n       want: [%lld,%lld] %s\n",
                        static_cast<long long>(got.start), static_cast<long long>(got.end),
                        got.text.toUtf8().constData(), static_cast<long long>(wantStart),
                        static_cast<long long>(wantEnd), wantText);
        ++g_fail;
    }
}

static void checkNoMerge(const char *name, const Subtitle::Cue &prev, const Subtitle::Cue &first)
{
    const auto r = Subtitle::mergeBoundaryCues(prev, first);
    const bool ok = !r.has_value();
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       意外合并为: %s\n", r->text.toUtf8().constData());
        ++g_fail;
    }
}

static Subtitle::Cue cue(qint64 s, qint64 e, const char *text,
                         QStringList kws = QStringList())
{
    Subtitle::Cue c;
    c.start = s;
    c.end = e;
    c.text = QString::fromUtf8(text);
    c.keywords = kws;
    return c;
}

int main()
{
    // 1. 跨界同句：前窗末条跨过本窗起点，尾部与本窗首条头部重叠
    {
        const auto r = Subtitle::mergeBoundaryCues(
            cue(43000, 47000, "所以这个算法的核心思想"),
            cue(45000, 48200, "核心思想是动态规划"));
        checkMerge("跨界同句合并", r.has_value(), r.value_or(cue(0, 0, "")),
                   "所以这个算法的核心思想是动态规划", 43000, 48200);
    }
    // 2. 本窗首条整体是前窗末条的后缀（前窗 +2s 语境完整覆盖了本窗碎片）
    {
        const auto r = Subtitle::mergeBoundaryCues(cue(43000, 47500, "核心思想是动态规划"),
                                                   cue(45000, 47000, "动态规划"));
        checkMerge("碎片完全包含于前条", r.has_value(), r.value_or(cue(0, 0, "")),
                   "核心思想是动态规划", 43000, 47500);
    }
    // 3. 无文本重叠：时间衔接但内容不同（真·相邻两句的极端垫尾）
    checkNoMerge("无文本重叠不并", cue(43000, 47200, "今天讲二叉树"),
                 cue(45000, 48000, "遍历有两种方式"));
    // 4. prev 未跨过本窗起点：相邻两句（句尾+0.8s 垫尾不算跨界）
    checkNoMerge("prev 未跨过起点不并", cue(43000, 45100, "上一句讲完了"),
                 cue(45000, 48000, "完事儿我们继续"));
    // 5. 重叠仅 1 字：证据不足不并
    checkNoMerge("单字重叠不并", cue(43000, 47200, "练习题"),
                 cue(45000, 48000, "题目是什么"));
    // 6. prev 起点不早于 first：顺序非法不并
    checkNoMerge("prev 起点不早于 first 不并", cue(46000, 48000, "后半句"),
                 cue(45000, 47000, "前半句"));
    // 7. 空文本不并
    checkNoMerge("prev 空文本不并", cue(43000, 47000, ""), cue(45000, 48000, "核心思想"));
    checkNoMerge("first 空文本不并", cue(43000, 47000, "核心思想"), cue(45000, 48000, ""));
    // 8. 关键词并集去重 + 时间取并集
    {
        const auto r = Subtitle::mergeBoundaryCues(
            cue(43000, 47000, "所以这个算法的核心思想", {QStringLiteral("算法")}),
            cue(45000, 48200, "核心思想是动态规划",
                {QStringLiteral("算法"), QStringLiteral("动态规划")}));
        if (r.has_value() && r->keywords.size() == 2
            && r->keywords.first() == QString::fromUtf8("算法")
            && r->keywords.last() == QString::fromUtf8("动态规划")) {
            std::printf("[PASS] 关键词并集去重\n");
        } else {
            std::printf("[FAIL] 关键词并集去重\n");
            ++g_fail;
        }
    }
    // 9. 长重叠（>2 字）：重叠 5 字语音 ≥1s，prev.end（含 0.8s 垫尾）明显越过
    // first.start + 900ms 才是真跨界的时间证据
    {
        const auto r = Subtitle::mergeBoundaryCues(cue(40000, 46300, "今天我们讲"),
                                                   cue(45000, 48000, "今天我们讲二叉树"));
        checkMerge("长重叠合并", r.has_value(), r.value_or(cue(0, 0, "")),
                   "今天我们讲二叉树", 40000, 48000);
    }
    // 11. 短停顿的真实口语重复（prev.end 盖过 first.start 但没越过垫尾量级）：
    // 是用户自己重复说的话，不是跨界重复转写——绝不合并（删词=丢用户的字）
    checkNoMerge("短停顿口语重复不并", cue(43000, 45600, "我们看第一小题"),
                 cue(45000, 48000, "第一小题很重要"));
    // 10. 重叠取最大匹配
    {
        const auto r = Subtitle::mergeBoundaryCues(cue(43000, 47200, "一二三四"),
                                                   cue(45000, 48000, "三四五六"));
        checkMerge("重叠取最大匹配", r.has_value(), r.value_or(cue(0, 0, "")),
                   "一二三四五六", 43000, 48000);
    }

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
