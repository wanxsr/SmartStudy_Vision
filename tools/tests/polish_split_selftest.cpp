// 字幕分句/去标点自测（非产品代码）：验证「标点只用于定位切分点、切完即弃」——
// 字幕文本不出现句读标点（用户 2026-10-19 定案），同时 3.14/12:30 等内部字符不受伤。
// 用法见 tools/polish_split_selftest.sh
#include "polish_split_inline.h"

#include <QString>
#include <QStringList>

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

static void checkL(const char *name, const QStringList &got, const QStringList &want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       got : %s\n", got.join(QStringLiteral(" | ")).toUtf8().constData());
        std::printf("       want: %s\n", want.join(QStringLiteral(" | ")).toUtf8().constData());
        ++g_fail;
    }
}

static Subtitle::Cue cue(qint64 s, qint64 e, const char *text)
{
    Subtitle::Cue c;
    c.start = s;
    c.end = e;
    c.text = QString::fromUtf8(text);
    return c;
}

int main()
{
    // ---- stripSentencePunct：句尾标点剥离 ----
    checkS("句尾双标点", stripSentencePunct(QStringLiteral("好了。。")), QStringLiteral("好了"));
    checkS("句尾数字后句点", stripSentencePunct(QStringLiteral("半径是3.")),
           QStringLiteral("半径是3"));
    checkS("纯标点", stripSentencePunct(QStringLiteral("，")), QString());
    checkS("无标点原样", stripSentencePunct(QStringLiteral("栈和队列")), QStringLiteral("栈和队列"));
    checkS("中文问号", stripSentencePunct(QStringLiteral("真的吗？")), QStringLiteral("真的吗"));
    checkS("连续点串删除", stripSentencePunctAll(QStringLiteral("等一下...然后")),
           QStringLiteral("等一下然后"));
    checkS("小数点不在点串中保留", stripSentencePunctAll(QStringLiteral("圆周率3.14很常用")),
           QStringLiteral("圆周率3.14很常用"));

    // ---- splitAtPunctuation：标点作切点且不进文本 ----
    checkL("逗号句号切分且不保留标点",
           splitAtPunctuation(QStringLiteral("所以这个算法，核心思想是动态规划。")),
           {QStringLiteral("所以这个算法"), QStringLiteral("核心思想是动态规划")});
    checkL("小数点不受伤",
           splitAtPunctuation(QStringLiteral("圆周率是3.14。")),
           {QStringLiteral("圆周率是3.14")});
    checkL("冒号在时间中不切",
           splitAtPunctuation(QStringLiteral("时间12:30开始上课")),
           {QStringLiteral("时间12:30开始上课")});
    checkL("多重标点连切",
           splitAtPunctuation(QStringLiteral("第一，注意分号；第二，注意缩进")),
           {QStringLiteral("第一"), QStringLiteral("注意分号"), QStringLiteral("第二"),
            QStringLiteral("注意缩进")});
    checkL("ASCII 点串视作省略号断句",
           splitAtPunctuation(QStringLiteral("这里要特别注意...然后看推导")),
           {QStringLiteral("这里要特别注意"), QStringLiteral("然后看推导")});

    // ---- splitCueForDisplay：整条链路（分句 + 时间分配 + 去标点）----
    {
        const auto parts = splitCueForDisplay(
            cue(0, 9000, "所以这个算法的核心思想，是把大问题拆成小问题，再用递归解决。"));
        bool noPunct = !parts.isEmpty();
        bool ordered = !parts.isEmpty() && parts.first().start == 0
                       && parts.last().end == 9000;
        for (int i = 0; i < parts.size(); ++i) {
            const QString &t = parts.at(i).text;
            if (t.contains(QLatin1Char(',')) || t.contains(QLatin1Char('.'))
                || t.contains(QStringLiteral("，")) || t.contains(QStringLiteral("。")))
                noPunct = false;
            if (i > 0 && parts.at(i).start < parts.at(i - 1).end)
                ordered = false;
        }
        std::printf("[%s] 长句三分且文本无句读（%1 条）\n",
                    (parts.size() == 3 && noPunct) ? "PASS" : "FAIL");
        if (parts.size() != 3 || !noPunct) {
            QStringList ts;
            for (const auto &p : parts)
                ts << p.text;
            std::printf("       got : %s\n", ts.join(QStringLiteral(" | ")).toUtf8().constData());
            ++g_fail;
        }
        std::printf("[%s] 时间轴连续收口原区间\n", ordered ? "PASS" : "FAIL");
        if (!ordered)
            ++g_fail;
    }
    {
        // 短行（≤16 可见字）不拆条（避免 2~3 字碎条），整行去句读
        const auto parts = splitCueForDisplay(cue(0, 4000, "好的，没问题。"));
        const bool ok = parts.size() == 1 && parts.first().text == QStringLiteral("好的没问题");
        std::printf("[%s] 短行不拆条、整行去句读\n", ok ? "PASS" : "FAIL");
        if (!ok) {
            std::printf("       got : %d 条 \"%s\"\n", parts.size(),
                        parts.isEmpty() ? "" : parts.first().text.toUtf8().constData());
            ++g_fail;
        }
    }
    {
        const auto parts = splitCueForDisplay(cue(0, 3000, "注意分号不能少。"));
        checkS("未分句短行去尾标点", parts.isEmpty() ? QString() : parts.first().text,
               QStringLiteral("注意分号不能少"));
    }
    {
        const auto parts = splitCueForDisplay(cue(0, 3000, "。。。"));
        std::printf("[%s] 纯标点文本返回空（finishJob 回退原文）\n",
                    parts.isEmpty() ? "PASS" : "FAIL");
        if (!parts.isEmpty())
            ++g_fail;
    }
    {
        // 无标点长句：连接词切分路径不受去标点影响
        const auto parts = splitCueForDisplay(
            cue(0, 8000, "我们把前面的知识复习一下因此要先回顾栈的原理"));
        const bool ok = parts.size() == 2
                        && parts.at(0).text == QStringLiteral("我们把前面的知识复习一下")
                        && parts.at(1).text == QStringLiteral("因此要先回顾栈的原理");
        std::printf("[%s] 无标点长句连接词切分不受影响\n", ok ? "PASS" : "FAIL");
        if (!ok)
            ++g_fail;
    }
    {
        // 短行内部的顿号也去（字幕不含任何句读），数字小数点保留
        const auto p1 = splitCueForDisplay(cue(0, 3000, "栈、队列都是线性表"));
        const auto p2 = splitCueForDisplay(cue(0, 3000, "圆周率约3.14很常用"));
        const bool ok = p1.size() == 1 && p1.first().text == QStringLiteral("栈队列都是线性表")
                        && p2.size() == 1 && p2.first().text == QStringLiteral("圆周率约3.14很常用");
        std::printf("[%s] 短行内部顿号去除、小数点保留\n", ok ? "PASS" : "FAIL");
        if (!ok)
            ++g_fail;
    }

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
