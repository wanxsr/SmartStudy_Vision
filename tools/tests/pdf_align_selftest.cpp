// PDF 对齐/页锚点自测（非产品代码）：验证讲义匹配与 [页 N] 链接化的核心纯函数。
// 覆盖：切词（CJK/ASCII/单字丢弃）、词边界命中计数、页匹配打分（含 minScore 挡噪）、
// 时刻区间合并（同页并段/跳页分段/尾延钳制）、页码锚点链接化（不吞时间戳链接）。
// 用法见 tools/pdf_align_selftest.sh
#include "pdf_align_inline.h"

#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdio>

static int g_fail = 0;

static void checkInt(const char *name, int got, int want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       got : %d\n       want: %d\n", got, want);
        ++g_fail;
    }
}

static void checkStr(const char *name, const QString &got, const QString &want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       got : %s\n       want: %s\n",
                    got.toUtf8().constData(), want.toUtf8().constData());
        ++g_fail;
    }
}

static void checkBool(const char *name, bool got, bool want)
{
    checkInt(name, got ? 1 : 0, want ? 1 : 0);
}

int main()
{
    // ---- 切词 ----
    // 功能词表只有中文虚词（与 QaTerms 同口径）："讲/和/的"被切掉，"今天"是内容词保留；
    // 英文 stopword（the/of…）不在表内、按词保留——词边界匹配下不影响页间区分度
    checkStr("切词：CJK 去功能词",
             splitMatchTerms(QStringLiteral("今天讲二叉树和队列的遍历")).join(QLatin1Char(',')),
             QStringLiteral("今天,二叉树,队列,遍历"));
    checkStr("切词：ASCII 小写化",
             splitMatchTerms(QStringLiteral("the Quick Sort algorithm")).join(QLatin1Char(',')),
             QStringLiteral("the,quick,sort,algorithm"));
    checkBool("切词：单字丢弃",
              splitMatchTerms(QStringLiteral("栈 是 a I 1")).contains(QStringLiteral("栈")),
              false);

    // ---- 词命中计数 ----
    checkInt("命中：ASCII 词边界（cat 不中 concatenate）",
             termHitCount(QStringLiteral("concatenate the strings"),
                          { QStringLiteral("cat") }),
             0);
    checkInt("命中：ASCII 词边界（独立词命中）",
             termHitCount(QStringLiteral("we categorize the cat"),
                          { QStringLiteral("cat") }),
             1);
    checkInt("命中：CJK contains（大小写无关）",
             termHitCount(QStringLiteral("快速排序的复杂度分析"),
                          { QStringLiteral("快速排序"), QStringLiteral("复杂度") }),
             2);
    checkInt("命中：多词去重计数",
             termHitCount(QStringLiteral("贝叶斯 bayes 贝叶斯"),
                          { QStringLiteral("贝叶斯"), QStringLiteral("bayes"), QStringLiteral("无") }),
             2);

    // ---- 页匹配 ----
    QVector<QPair<int, QString>> pages = {
        { 1, QStringLiteral("第一章 线性表：顺序存储与链式存储的定义") },
        { 2, QStringLiteral("第二章 二叉树的遍历：前序、中序、后序三种遍历方式") },
        { 3, QStringLiteral("第三章 图的存储：邻接矩阵与邻接表") },
    };
    const auto index = buildIndex(pages);
    checkInt("页匹配：强命中取最高分页",
             matchPage(QStringLiteral("二叉树的遍历 前序 中序"), index),
             2);
    checkInt("页匹配：低于 minScore 判无对齐",
             matchPage(QStringLiteral("存储 定义"), index), // 各页只中 1 词（顺序存储≠存储）→ 0
             0);
    // 并列取更早页：两页对"线性表"同分（minScore 放宽到 1 才能到并列区）
    const QVector<QPair<int, QString>> tiePages = {
        { 5, QStringLiteral("线性表 链式存储") },
        { 7, QStringLiteral("线性表 顺序存储") },
    };
    checkInt("页匹配：并列取更早页",
             matchPage(QStringLiteral("线性表"), buildIndex(tiePages), 1),
             5);

    // ---- 区间合并 ----
    QVector<QPair<qint64, int>> hits = {
        { 10000, 2 }, { 30000, 2 }, { 45000, 2 },   // 连续同页（间隔 ≤ 20s）→ 一段
        { 120000, 3 },                              // 跳页 → 新段
        { 80000, 0 },                               // 页 0 忽略
    };
    const auto ranges = mergeRanges(hits);
    checkInt("合并：区间数（同页并段/跳页分段/页0忽略）", ranges.size(), 2);
    if (ranges.size() == 2) {
        checkInt("合并：首段页码", ranges[0].page, 2);
        checkInt("合并：首段起点", int(ranges[0].startMs / 1000), 10);
        // 尾延 8s 且被下段起点钳制：45s+8s=53s < 120s-1
        checkInt("合并：首段终点(尾延)", int(ranges[0].endMs / 1000), 53);
        checkInt("合并：次段页码", ranges[1].page, 3);
    }

    // ---- 页码锚点链接化 ----
    checkBool("锚点：[页 12] 链接化含页号",
              linkifyPageRefs(QStringLiteral("见[页 12]的公式"), { QStringLiteral("D:/x/y.pdf") })
                  .contains(QStringLiteral("n=12")),
              true);
    checkBool("锚点：链接协议与候选表编码",
              linkifyPageRefs(QStringLiteral("[页 3]"), { QStringLiteral("D:/x/y.pdf") })
                  .startsWith(QStringLiteral("<a href=\"pdfpage://p/")),
              true);
    checkBool("锚点：无页码锚点则原样",
              linkifyPageRefs(QStringLiteral("没有引用的句子"), { QStringLiteral("D:/x/y.pdf") })
                  == QStringLiteral("没有引用的句子"),
              true);
    checkBool("锚点：已链接的时间戳不被破坏",
              linkifyPageRefs(QStringLiteral("<a href=\"#t=65\">[01:05]</a> [页 2]"),
                              { QStringLiteral("D:/x/a.pdf") })
                  .contains(QStringLiteral("<a href=\"#t=65\">")),
              true);
    checkBool("锚点：多候选表以 | 连接编码",
              linkifyPageRefs(QStringLiteral("[页 5]"),
                              { QStringLiteral("D:/x/a.pdf"), QStringLiteral("D:/y/b.pdf") })
                  .contains(QStringLiteral("D%3A%2Fx%2Fa.pdf%7CD")),
              true);

    std::printf("\n%s（失败 %d 项）\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
