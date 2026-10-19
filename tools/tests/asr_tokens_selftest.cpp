// ASR 切条自测（非产品代码）：验证 tokensToCues 的停顿断句与碎条合并——
// ≤2 字碎条（如“x一”“y一”因说话停顿单独成条）并回前条，不单起一行；
// 合并后可见字数上限 24、较长碎条/无前条时不并。
// 用法见 tools/asr_tokens_selftest.sh
#include "asr_tokens_inline.h"

#include <QString>
#include <QVector>

#include <cstdio>

static int g_fail = 0;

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

// 造 token 流：依次给定 (文本, 起始秒)，模拟“x一”与“y一”间停顿的典型输出
static QVector<TokenItem> toks(std::initializer_list<std::pair<const char *, double>> list)
{
    QVector<TokenItem> v;
    for (const auto &p : list) {
        TokenItem t;
        t.text = QString::fromUtf8(p.first);
        t.startSec = p.second;
        v << t;
    }
    return v;
}

int main()
{
    // 1. 停顿切出的 2 字碎条并回前条
    {
        // 0.0~1.2s 连说“m一这个物体的质心坐标是x一”，1.6s 停顿后说“y一”
        const auto cues = tokensToCues(
            toks({{"m", 0.0}, {"一", 0.2}, {"这", 0.4}, {"个", 0.5}, {"物", 0.6},
                  {"体", 0.7}, {"的", 0.8}, {"质", 0.9}, {"心", 1.0}, {"坐", 1.05},
                  {"标", 1.1}, {"是", 1.15}, {"x", 1.2}, {"一", 1.3},
                  {"y", 1.8}, {"一", 1.9}}),
            0, 45000);
        QStringList texts;
        for (const auto &c : cues)
            texts << c.text;
        checkL("两字碎条并回前条",
               texts, {QStringLiteral("m一这个物体的质心坐标是x一y一")});
    }
    // 2. 较长碎条不并（仍是独立一条）
    {
        const auto cues = tokensToCues(
            toks({{"我们", 0.0}, {"继续", 0.3},
                  {"下面来看这一道综合大题的讲解", 1.5}}),
            0, 45000);
        QStringList texts;
        for (const auto &c : cues)
            texts << c.text;
        checkL("较长停顿分段保留",
               texts, {QStringLiteral("我们继续"), QStringLiteral("下面来看这一道综合大题的讲解")});
    }
    // 3. 停顿 + 语气词碎片也并回
    {
        const auto cues = tokensToCues(
            toks({{"答案是", 0.0}, {"三", 0.3},
                  {"嗯", 1.5}}),
            0, 45000);
        QStringList texts;
        for (const auto &c : cues)
            texts << c.text;
        checkL("碎条含语气词照并",
               texts, {QStringLiteral("答案是三嗯")});
    }
    // 4. 劈词断句回接（用户实测：“等于”被切成“等|于”）：前条以开放字“等”收尾
    {
        const auto cues = tokensToCues(
            toks({{"那", 0.0}, {"我们", 0.2}, {"就", 0.4}, {"写出", 0.6}, {"一个", 0.9},
                  {"y", 1.1}, {"c", 1.2}, {"等", 1.3},
                  {"于", 2.3}, {"零", 2.4}, {"好", 2.6}, {"第一", 2.8}, {"步", 3.0},
                  {"完成", 3.2}}),
            0, 45000);
        QStringList texts;
        for (const auto &c : cues)
            texts << c.text;
        checkL("劈词断句（等|于）回接",
               texts, {QStringLiteral("那我们就写出一个yc等于零好第一步完成")});
    }
    // 5. 正常句尾（非开放字）不并
    {
        const auto cues = tokensToCues(
            toks({{"我们继续", 0.0},
                  {"下面来看这一道综合大题的讲解", 1.5}}),
            0, 45000);
        QStringList texts;
        for (const auto &c : cues)
            texts << c.text;
        checkL("正常句尾不并",
               texts, {QStringLiteral("我们继续"), QStringLiteral("下面来看这一道综合大题的讲解")});
    }

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
