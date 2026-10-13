// ===== 提炼分块/解析/合并 + 画面采样 自测（离线）=====
// 校验的是 gen_qa_extract.sh 从 src/llm/qaagent.cpp 原样抽出的真实实现。
// 背景：提炼曾是单请求 12000 字截断（1 小时以上丢后半段）且只认字幕文本；
// 分块 + 视觉扫帧改造后，分块/合并/采样的纯函数在这里逐用例把关。
#include "qa_extract_inline.h"

#include <cstdio>
#include <functional>

static int g_failed = 0;
static void check(bool ok, const char *name, const std::function<void()> &dump = {})
{
    if (ok) {
        printf("[PASS] %s\n", name);
        return;
    }
    ++g_failed;
    printf("[FAIL] %s\n", name);
    if (dump)
        dump();
}

static Subtitle::Cue cue(qint64 startMs, qint64 endMs, const char *text)
{
    Subtitle::Cue c;
    c.start = startMs;
    c.end = endMs;
    c.text = QString::fromUtf8(text);
    return c;
}

static void testSplitChunks()
{
    // 空输入
    check(QaExtract::splitTranscriptChunks({}, 12000).isEmpty(), "分块：空 cue 返回空");

    // 预算内 → 单块，内容与顺序完整
    QVector<Subtitle::Cue> small;
    small << cue(0, 2000, "第一节") << cue(5000, 8000, "讲栈") << cue(9000, 12000, "讲队列");
    const auto one = QaExtract::splitTranscriptChunks(small, 12000);
    check(one.size() == 1, "分块：预算内单块");
    check(one.value(0).contains(QStringLiteral("[0:05] 讲栈"))
              && one.value(0).contains(QStringLiteral("[0:09] 讲队列")),
          "分块：块内行格式 [MM:SS] 文本且时间有序");

    // 超预算 → 多块：不丢条目、各块不超预算过多、顺序保持
    QVector<Subtitle::Cue> many;
    for (int i = 0; i < 200; ++i)
        many << cue(i * 3000, i * 3000 + 2000, "这是一条比较长的字幕内容用于撑大材料体积");
    const auto parts = QaExtract::splitTranscriptChunks(many, 800);
    check(parts.size() >= 3, "分块：超预算切多块");
    int totalLines = 0;
    bool ordered = true;
    for (const QString &p : parts) {
        const auto lines = p.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        totalLines += lines.size();
        qint64 prev = -1;
        for (const QString &l : lines) {
            const auto items = QaExtract::parseTimedItems(l);
            if (items.size() == 1) {
                if (items.first().first < prev)
                    ordered = false;
                prev = items.first().first;
            }
        }
    }
    check(totalLines == 200, "分块：切块不丢条目");
    check(ordered, "分块：各块内时间有序");

    // 单句超预算也自成一块不丢
    QVector<Subtitle::Cue> huge;
    huge << cue(0, 1000, "短");
    QString longText(2000, QChar(0x957F)); // "长"：多字节字符不能用字面量构造 QChar
    huge << cue(2000, 5000, longText.toUtf8().constData());
    const auto two = QaExtract::splitTranscriptChunks(huge, 100);
    check(two.size() == 2 && two.at(1).contains(QChar(0x957F)), "分块：超长单句自成一段不丢");
}

static void testParseTimedItems()
{
    const auto a = QaExtract::parseTimedItems(
        QStringLiteral("开场白不算条目\n[1:02] 求极限的两种方法\n结尾也不算"));
    check(a.size() == 1 && a.first().first == 62000
              && a.first().second == QStringLiteral("求极限的两种方法"),
          "解析：[MM:SS] 行提取、无时间戳行忽略");

    const auto b = QaExtract::parseTimedItems(QStringLiteral("[1:02:03] 全时长格式"));
    check(b.size() == 1 && b.first().first == 3723000, "解析：[H:MM:SS] 小时格式");

    const auto c = QaExtract::parseTimedItems(QStringLiteral("【12:30】全角括号"));
    check(c.size() == 1 && c.first().first == 750000, "解析：全角【】括号兼容");

    const auto d = QaExtract::parseTimedItems(QStringLiteral("1. [3:05] 带列表编号"));
    check(d.size() == 1 && d.first().first == 185000, "解析：时间戳前列表编号兼容");

    const auto e = QaExtract::parseTimedItems(QStringLiteral("（本段无）\n[3:00]\n[xx] 乱"));
    check(e.isEmpty(), "解析：空内容/乱码行不算条目");
}

static void testMergeTimedItems()
{
    // 多路输出按时间交错合并
    const QString merged = QaExtract::mergeTimedItems(
        { QStringLiteral("[0:10] 开场介绍\n[2:00] 第二题 二叉树"),
          QStringLiteral("[0:30] 第一题 链表反转"),
          QStringLiteral("[5:00] 总结") });
    check(merged == QStringLiteral("[0:10] 开场介绍\n[0:30] 第一题 链表反转\n"
                                   "[2:00] 第二题 二叉树\n[5:00] 总结"),
          "合并：多路按时间排序拼接");

    // 同文去重（全片范围，保留最早）：常驻板书被多张采样帧重复报告只留一条
    const QString dedup = QaExtract::mergeTimedItems(
        { QStringLiteral("[12:30] 第1题：求极限"),
          QStringLiteral("[12:32] 第1题 求极限") });
    check(dedup.count(QLatin1Char('\n')) == 0 && dedup.contains(QStringLiteral("第1题")),
          "合并：同文去重（忽略标点空白）");

    // 远隔同文同样去重、保留最早一条（常驻板书跨采样帧重复的形态）
    const QString far = QaExtract::mergeTimedItems(
        { QStringLiteral("[1:00] 期末复习重点"), QStringLiteral("[40:00] 期末复习重点") });
    check(far == QStringLiteral("[1:00] 期末复习重点"), "合并：远隔同文去重保留最早");

    // 同时刻不同文 → 两条都留（并列条目是常态）
    const QString same = QaExtract::mergeTimedItems(
        { QStringLiteral("[2:00] 第一题 求极限"), QStringLiteral("[2:01] 第二题 求导数") });
    check(same.count(QLatin1Char('\n')) == 1, "合并：同刻不同文都保留");

    // 全无条目 → 回传第一份非空原文（模型的说明要能到达用户）
    const QString prose = QaExtract::mergeTimedItems(
        { QString(), QStringLiteral("材料不足，未发现符合要求的条目。") });
    check(prose == QStringLiteral("材料不足，未发现符合要求的条目。"), "合并：全无条目回传原文说明");

    // 全是分段占位符 → 不把占位符当答案，返回空走"没有产出"报错
    check(QaExtract::mergeTimedItems(
              { QStringLiteral("（本段无）"), QStringLiteral("（本段无）") })
              .isEmpty(),
          "合并：全占位符返回空而非占位符");

    // 占位符 + 真条目混出 → 占位符不参与，条目正常合并
    const QString mixed = QaExtract::mergeTimedItems(
        { QStringLiteral("（本段无）"), QStringLiteral("[3:00] 第一题 求极限") });
    check(mixed == QStringLiteral("[3:00] 第一题 求极限"), "合并：占位符与条目混出只留条目");

    check(QaExtract::mergeTimedItems({}).isEmpty(), "合并：全空输入返回空");
}

static void testSampleTimestamps()
{
    check(QaScan::sampleTimestamps(0, 48, 10000).isEmpty(), "采样：horizon 0 返回空");
    check(QaScan::sampleTimestamps(60000, 0, 10000).isEmpty(), "采样：maxFrames 0 返回空");

    // 15 分钟：48 帧、间隔 ~18.75s、中点起步、不越界
    const auto a = QaScan::sampleTimestamps(900000, 48, 10000);
    check(a.size() == 48, "采样：15 分钟取满 48 帧");
    check(a.first() == 9375 && a.last() < 900000, "采样：首帧取窗中点、末帧不越界");
    bool spacingOk = true;
    for (int i = 1; i < a.size(); ++i)
        if (a.at(i) - a.at(i - 1) != 18750)
            spacingOk = false;
    check(spacingOk, "采样：等间隔");

    // 1 小时：帧数封顶后间隔拉开到 75s，仍铺满全片（不是只扫开头）
    const auto b = QaScan::sampleTimestamps(3600000, 48, 10000);
    check(b.size() == 48 && b.last() >= 3600000 - 75000, "采样：1 小时铺满全片");

    // 45 秒短视频：最小间隔 10s 保底 → 4 帧
    const auto c = QaScan::sampleTimestamps(45000, 48, 10000);
    check(c == (QVector<qint64>{ 5000, 15000, 25000, 35000 }), "采样：短视频按最小间隔保底");

    bool increasing = true;
    for (int i = 1; i < b.size(); ++i)
        if (b.at(i) <= b.at(i - 1))
            increasing = false;
    check(increasing, "采样：严格递增");
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0); // 无缓冲：崩溃时已过的用例仍可见
    testSplitChunks();
    testParseTimedItems();
    testMergeTimedItems();
    testSampleTimestamps();
    printf(g_failed == 0 ? "\n全部通过\n" : "\n有 %d 项失败\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
