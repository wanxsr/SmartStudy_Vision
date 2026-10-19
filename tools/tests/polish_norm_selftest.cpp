// 格式规范化/去冗余自测（非产品代码）：验证全角→半角归一化与口头冗余纯删除护栏。
// 覆盖：全角数字/字母/符号/空格、冗余片段白名单（语气词串/口癖词/(然后)+/标点串）、
// 纯删除判定（替换/删实词/删空/无改动拒绝）。
// 用法见 tools/polish_norm_selftest.sh
#include "polish_norm_inline.h"

#include <QString>

#include <cstdio>

static int g_fail = 0;

static void checkS(const char *name, const QString &got, const QString &want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s  got=\"%s\" want=\"%s\"\n", ok ? "PASS" : "FAIL", name,
                got.toUtf8().constData(), want.toUtf8().constData());
    if (!ok)
        ++g_fail;
}

static void checkB(const char *name, bool got, bool want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        ++g_fail;
}

int main()
{
    // ---- applyWidthNormalization：全角→半角 ----
    checkS("全角数字", applyWidthNormalization(QStringLiteral("１２３")),
           QStringLiteral("123"));
    checkS("全角字母", applyWidthNormalization(QStringLiteral("ＡＢＣ")),
           QStringLiteral("ABC"));
    checkS("全角符号", applyWidthNormalization(QStringLiteral("３km，成本１０％")),
           QStringLiteral("3km,成本10%"));
    checkS("全角空格", applyWidthNormalization(QStringLiteral("前　后")),
           QStringLiteral("前 后"));
    checkS("中文与半角不受影响", applyWidthNormalization(QStringLiteral("栈和队列 abc")),
           QStringLiteral("栈和队列 abc"));
    checkS("分数字形不变", applyWidthNormalization(QStringLiteral("½⅔")),
           QStringLiteral("½⅔"));

    // ---- isFillerRemovalOnly：纯删除白名单 ----
    checkB("删 嗯，那个， 前缀",
           isFillerRemovalOnly(QStringLiteral("嗯，那个，我们继续"),
                               QStringLiteral("我们继续")),
           true);
    checkB("删 然后然后 口误重复",
           isFillerRemovalOnly(QStringLiteral("然后然后我们看下一题"),
                               QStringLiteral("我们看下一题")),
           true);
    checkB("删 就是说",
           isFillerRemovalOnly(QStringLiteral("就是说这个原理很简单"),
                               QStringLiteral("这个原理很简单")),
           true);
    checkB("尾部语气词",
           isFillerRemovalOnly(QStringLiteral("我们先到这里啊"),
                               QStringLiteral("我们先到这里")),
           true);
    checkB("对吧 删除",
           isFillerRemovalOnly(QStringLiteral("这样就完成了对吧"),
                               QStringLiteral("这样就完成了")),
           true);
    checkB("删实词拒绝（谢谢 不在白名单）",
           isFillerRemovalOnly(QStringLiteral("谢谢大家"), QStringLiteral("大家")),
           false);
    checkB("替换拒绝（非纯删除）",
           isFillerRemovalOnly(QStringLiteral("嗯那个问题"), QStringLiteral("呃这个问题")),
           false);
    checkB("删出歧义拒绝（问题 被连带删）",
           isFillerRemovalOnly(QStringLiteral("嗯那个问题"), QStringLiteral("嗯那个")),
           false);
    checkB("删空拒绝", isFillerRemovalOnly(QStringLiteral("嗯嗯"), QString()), false);
    checkB("无改动不算", isFillerRemovalOnly(QStringLiteral("正常句子"),
                                             QStringLiteral("正常句子")),
           false);
    checkB("变长拒绝", isFillerRemovalOnly(QStringLiteral("我们"), QStringLiteral("我们呀")),
           false);

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
