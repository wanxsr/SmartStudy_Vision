// 实时字幕覆盖区间工具自测（非产品代码）：验证断点续识别的补洞定位与窗口夹紧。
// 覆盖：区间定位（含链式合并/片尾规则）、空洞右端查找、窗口长度夹紧（空洞/片尾/双夹）。
// 用法见 tools/asr_window_selftest.sh
#include "asr_window_inline.h"

#include <QPair>
#include <QVector>

#include <cstdio>

static int g_fail = 0;

static void checkI(const char *name, qint64 got, qint64 want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s (got %lld, want %lld)\n", ok ? "PASS" : "FAIL", name,
                static_cast<long long>(got), static_cast<long long>(want));
    if (!ok)
        ++g_fail;
}

using R = QPair<qint64, qint64>;
static QVector<R> cov(std::initializer_list<R> list) { return QVector<R>(list); }

int main()
{
    // ---- coveredStartAfter：严格大于 pos 的第一个已覆盖区间起点 ----
    checkI("空覆盖：无右端", coveredStartAfter({}, 0), -1);
    checkI("pos 在首区间前：返回首区间起点",
           coveredStartAfter(cov({R{100, 200}, R{300, 400}}), 0), 100);
    checkI("pos 在区间内：返回下一区间起点",
           coveredStartAfter(cov({R{100, 200}, R{300, 400}}), 150), 300);
    checkI("pos 在末区间内：无右端",
           coveredStartAfter(cov({R{100, 200}, R{300, 400}}), 350), -1);
    checkI("pos 恰在区间起点：不含自身",
           coveredStartAfter(cov({R{100, 200}, R{300, 400}}), 300), -1);
    checkI("pos 在两区间之间：返回后区间起点",
           coveredStartAfter(cov({R{100, 200}, R{300, 400}}), 250), 300);

    // ---- nextUncovered：跳过相交区间；片尾(留1s)返回 -1 ----
    checkI("无覆盖：返回起点", nextUncovered({}, 0, 300000), 0);
    checkI("无覆盖：任意起点原样返回", nextUncovered({}, 150000, 300000), 150000);
    checkI("起点被覆盖：跳到区间尾", nextUncovered(cov({R{0, 60000}}), 0, 300000), 60000);
    checkI("链式区间：一路跳到最尾",
           nextUncovered(cov({R{0, 60000}, R{60000, 120000}}), 0, 300000), 120000);
    checkI("离散区间：停在空洞",
           nextUncovered(cov({R{0, 60000}, R{70000, 80000}}), 0, 300000), 60000);
    checkI("覆盖到片尾：返回 -1", nextUncovered(cov({R{0, 300000}}), 0, 300000), -1);
    checkI("覆盖到片尾前 1s 内：返回 -1", nextUncovered(cov({R{0, 299500}}), 0, 300000), -1);
    checkI("覆盖到片尾前 1s 外：返回区间尾",
           nextUncovered(cov({R{0, 298500}}), 0, 300000), 298500);
    checkI("时长未知：不启用片尾规则", nextUncovered(cov({R{0, 60000}}), 0, 0), 60000);
    checkI("负起点：钳到 0", nextUncovered(cov({R{0, 60000}}), -5000, 300000), 60000);

    // ---- windowLenMs：45s 上限内夹到空洞右端与片尾 ----
    constexpr qint64 kWin = 45000;
    checkI("空洞夹紧：窗口只补洞",
           windowLenMs(10000, 20000, 300000, kWin), 10000);
    checkI("无右端限制：整窗", windowLenMs(10000, -1, 300000, kWin), kWin);
    checkI("片尾夹紧", windowLenMs(290000, -1, 300000, kWin), 10000);
    checkI("双夹取最小", windowLenMs(10000, 20000, 15000, kWin), 5000);
    checkI("片尾小残段", windowLenMs(299500, -1, 300000, kWin), 500);
    checkI("起点已到片尾：0", windowLenMs(300000, -1, 300000, kWin), 0);
    checkI("右端非法(<=start)：忽略限制", windowLenMs(20000, 10000, 300000, kWin), kWin);
    checkI("空洞远小于窗口：只补空洞", windowLenMs(0, 3000, 300000, kWin), 3000);

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
