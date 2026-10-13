// 答疑检索切词自测（非产品代码）：验证 QaTerms::splitTerms 的真实实现。
// 覆盖：疑问句提取内容词、虚词/口语动词切分、单字词丢弃、全功能词回退、
//       去重、中英混合、词数上限。
// 用法见 tools/qa_terms_selftest.sh
#include "qa_terms_inline.h"

#include <QString>
#include <QStringList>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, const QStringList &got, const QStringList &want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       got : %s\n", got.join(QLatin1Char('|')).toUtf8().constData());
        std::printf("       want: %s\n", want.join(QLatin1Char('|')).toUtf8().constData());
        ++g_fail;
    }
}

int main()
{
    // 疑问句 → 只留内容词（疑问词/虚词被切掉）
    check(QStringLiteral("疑问句提取内容词").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("什么是二叉树")),
          { QStringLiteral("二叉树") });

    // 口语动词/助词切分（实现本身也是功能词，不作为检索词）
    check(QStringLiteral("口语动词切分").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("讲一下快速排序的实现")),
          { QStringLiteral("快速排序") });

    // 单字内容词丢弃（≥2 字才保留），多词按出现序
    check(QStringLiteral("单字词丢弃").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("栈和队列的区别")),
          { QStringLiteral("队列"), QStringLiteral("区别") });

    // 全被功能词切光 → 回退标点切分，保证至少有词可匹配
    check(QStringLiteral("全功能词回退").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("讲了啥")),
          { QStringLiteral("讲了啥") });

    // 无功能词的完整词保持原样
    check(QStringLiteral("完整词保留").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("动态规划")),
          { QStringLiteral("动态规划") });

    // 重复词去重（前段与后段共享"二叉树"）
    check(QStringLiteral("重复去重").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("二叉树，二叉树的遍历")),
          { QStringLiteral("二叉树"), QStringLiteral("遍历") });

    // 中英混合
    check(QStringLiteral("中英混合").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("BFS和DFS的区别")),
          { QStringLiteral("BFS"), QStringLiteral("DFS"), QStringLiteral("区别") });

    // 数字混合（"第3题"是常见提问形态，时间戳/编号不可被切散）
    check(QStringLiteral("数字混合编号").toUtf8().constData(),
          QaTerms::splitTerms(QStringLiteral("第3题的步骤")),
          { QStringLiteral("第3题"), QStringLiteral("步骤") });

    // 词数上限 kMaxTerms=12
    QStringList want12;
    for (int i = 0; i < 15; ++i)
        want12 << QStringLiteral("词%1").arg(i);
    const QStringList got =
        QaTerms::splitTerms(want12.join(QStringLiteral("，")));
    check(QStringLiteral("词数上限12").toUtf8().constData(), got, want12.mid(0, 12));

    // ---- splitSearchTerms（搜索回退切词，宽松版）----

    // 单字内容词保留（学科主体常是单字："栈的应用"的"栈"）
    check(QStringLiteral("宽松版保留单字").toUtf8().constData(),
          QaTerms::splitSearchTerms(QStringLiteral("栈的应用")),
          { QStringLiteral("栈"), QStringLiteral("应用") });

    // 整词无功能词时原样保留
    check(QStringLiteral("宽松版整词").toUtf8().constData(),
          QaTerms::splitSearchTerms(QStringLiteral("二叉树")),
          { QStringLiteral("二叉树") });

    // 全功能词 → 空（调用方据此维持"没找到"回执）
    check(QStringLiteral("宽松版全功能词").toUtf8().constData(),
          QaTerms::splitSearchTerms(QStringLiteral("的了")),
          {});

    std::printf("\n%d 项失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
