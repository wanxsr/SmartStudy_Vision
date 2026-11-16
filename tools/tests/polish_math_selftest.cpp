// 下标/上标/分数识别自测（非产品代码）：验证 CO₂/x₁/½ 换写的判定与确定性换写。
// 覆盖：纯上下标换写恒放行（数字值不得变）、分数换写需读法在场、口语分数
// 确定性换写（含 百分之 不误伤、复合数字、无字形退回 y/x）。
// 用法见 tools/polish_math_selftest.sh
#include "polish_math_inline.h"

#include <QChar>
#include <QString>

#include <cstdio>

static int g_fail = 0;

static void checkB(const char *name, bool got, bool want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        ++g_fail;
}

static void checkS(const char *name, const QString &got, const QString &want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s  got=\"%s\" want=\"%s\"\n", ok ? "PASS" : "FAIL", name,
                got.toUtf8().constData(), want.toUtf8().constData());
    if (!ok)
        ++g_fail;
}

int main()
{
    // ---- isPureScriptSwap：数字→同值上/下标，纯格式变换放行 ----
    checkB("CO2→CO₂ 放行",
           isPureScriptSwap(QStringLiteral("CO2"), QStringLiteral("CO₂")), true);
    checkB("H2O→H₂O 放行",
           isPureScriptSwap(QStringLiteral("H2O"), QStringLiteral("H₂O")), true);
    checkB("x1和x2→x₁和x₂ 放行",
           isPureScriptSwap(QStringLiteral("x1和x2"), QStringLiteral("x₁和x₂")), true);
    checkB("x2→x²（上标）放行",
           isPureScriptSwap(QStringLiteral("x2"), QStringLiteral("x²")), true);
    checkB("多位上下标 x12→x¹² 放行",
           isPureScriptSwap(QStringLiteral("x12"), QStringLiteral("x¹²")), true);
    checkB("数字值变化不放行（CO2→CO₃）",
           isPureScriptSwap(QStringLiteral("CO2"), QStringLiteral("CO₃")), false);
    checkB("变量中文序号下标 x一→x₁ 放行",
           isPureScriptSwap(QStringLiteral("x一"), QStringLiteral("x₁")), true);
    checkB("变量中文序号 y二→y₂ 放行",
           isPureScriptSwap(QStringLiteral("y二"), QStringLiteral("y₂")), true);
    checkB("中文序号值不符不放行（x一→x₂）",
           isPureScriptSwap(QStringLiteral("x一"), QStringLiteral("x₂")), false);
    checkB("非序号汉字不放行（x们→x₁）",
           isPureScriptSwap(QStringLiteral("x们"), QStringLiteral("x₁")), false);
    checkB("非数字改动不放行",
           isPureScriptSwap(QStringLiteral("abc"), QStringLiteral("abd")), false);
    checkB("长度变化不放行",
           isPureScriptSwap(QStringLiteral("CO2"), QStringLiteral("CO22")), false);
    checkB("无改动不算换写",
           isPureScriptSwap(QStringLiteral("CO2"), QStringLiteral("CO2")), false);

    // ---- isFractionConversion：读法在场 + 引入分数字形/比值 ----
    checkB("二分之一→½ 放行",
           isFractionConversion(QStringLiteral("二分之一"), QStringLiteral("½")), true);
    checkB("三分之二→⅔ 放行",
           isFractionConversion(QStringLiteral("三分之二"), QStringLiteral("⅔")), true);
    checkB("七分之二→2/7（比值形式）放行",
           isFractionConversion(QStringLiteral("七分之二"), QStringLiteral("2/7")), true);
    checkB("无“分之”读法不放行",
           isFractionConversion(QStringLiteral("一半"), QStringLiteral("½")), false);
    checkB("读法在场但没引入分数不放行",
           isFractionConversion(QStringLiteral("二分之一"), QStringLiteral("二分之二")), false);

    // ---- parseSmallNum ----
    checkB("中文数字 七", parseSmallNum(QStringLiteral("七")) == 7, true);
    checkB("十", parseSmallNum(QStringLiteral("十")) == 10, true);
    checkB("十二", parseSmallNum(QStringLiteral("十二")) == 12, true);
    checkB("二十一", parseSmallNum(QStringLiteral("二十一")) == 21, true);
    checkB("九十九", parseSmallNum(QStringLiteral("九十九")) == 99, true);
    checkB("百 不解析（百分之不误伤）",
           parseSmallNum(QStringLiteral("百")) < 0, true);
    checkB("一百八十", parseSmallNum(QStringLiteral("一百八十")) == 180, true);
    checkB("二百五十", parseSmallNum(QStringLiteral("二百五十")) == 250, true);
    checkB("ASCII 12", parseSmallNum(QStringLiteral("12")) == 12, true);
    checkB("零 不作分子", parseSmallNum(QStringLiteral("零")) < 0, true);

    // ---- applySpokenFractions：确定性换写 ----
    checkS("面积是二分之一", applySpokenFractions(QStringLiteral("面积是二分之一")),
           QStringLiteral("面积是½"));
    checkS("三分之二的人", applySpokenFractions(QStringLiteral("三分之二的人")),
           QStringLiteral("⅔的人"));
    checkS("四分之三", applySpokenFractions(QStringLiteral("四分之三")),
           QStringLiteral("¾"));
    checkS("十分之一", applySpokenFractions(QStringLiteral("十分之一")),
           QStringLiteral("⅒"));
    checkS("无字形退回 y/x", applySpokenFractions(QStringLiteral("七分之二")),
           QStringLiteral("2/7"));
    checkS("复合分母 二十一分之一", applySpokenFractions(QStringLiteral("二十一分之一")),
           QStringLiteral("1/21"));
    checkS("百分之三十 不动", applySpokenFractions(QStringLiteral("百分之三十")),
           QStringLiteral("百分之三十"));
    checkS("没有分数原样", applySpokenFractions(QStringLiteral("栈和队列")),
           QStringLiteral("栈和队列"));
    checkS("多处分数", applySpokenFractions(QStringLiteral("先算二分之一再算三分之二")),
           QStringLiteral("先算½再算⅔"));

    // ---- applySpokenDegrees：角度确定性换写 ----
    checkS("九十度→90°", applySpokenDegrees(QStringLiteral("直角是九十度")),
           QStringLiteral("直角是90°"));
    checkS("四十五度→45°", applySpokenDegrees(QStringLiteral("旋转四十五度")),
           QStringLiteral("旋转45°"));
    checkS("一百八十度→180°", applySpokenDegrees(QStringLiteral("方向旋转了一百八十度")),
           QStringLiteral("方向旋转了180°"));
    checkS("三十度→30°", applySpokenDegrees(QStringLiteral("温度三十度")),
           QStringLiteral("温度30°"));
    checkS("一度（副词）不转", applySpokenDegrees(QStringLiteral("他一度下降")),
           QStringLiteral("他一度下降"));
    // <10 的中文数字度数多为副词/量词用法（二度当选、三度蝉联），不转角度符号
    checkS("二度（副词）不转", applySpokenDegrees(QStringLiteral("他二度当选")),
           QStringLiteral("他二度当选"));
    checkS("温度/制度（无数词前缀）不转", applySpokenDegrees(QStringLiteral("这个制度很好")),
           QStringLiteral("这个制度很好"));
    checkS("三十六度→36°", applySpokenDegrees(QStringLiteral("体温三十六度")),
           QStringLiteral("体温36°"));

    // ---- applySpokenScripts：口述上下标记法 ----
    checkS("CO下标2→CO₂", applySpokenScripts(QStringLiteral("二氧化碳就是CO下标2")),
           QStringLiteral("二氧化碳就是CO₂"));
    checkS("x下标1→x₁", applySpokenScripts(QStringLiteral("质心坐标x下标1")),
           QStringLiteral("质心坐标x₁"));
    checkS("多位下标 x下标12→x₁₂", applySpokenScripts(QStringLiteral("x下标12")),
           QStringLiteral("x₁₂"));
    checkS("10上标3→10³", applySpokenScripts(QStringLiteral("10的上标3次方")),
           QStringLiteral("10的³次方"));
    checkS("中文序号 下标一→₁", applySpokenScripts(QStringLiteral("x下标一")),
           QStringLiteral("x₁"));
    checkS("术语讨论不误伤", applySpokenScripts(QStringLiteral("什么是下标")),
           QStringLiteral("什么是下标"));
    checkS("下标后无数字不误伤", applySpokenScripts(QStringLiteral("这个下标数字表示")),
           QStringLiteral("这个下标数字表示"));

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
