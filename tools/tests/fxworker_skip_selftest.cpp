// ===== 滤镜工作线程静态跳帧自测（离线，链真实 videofxworker + videoenhancer）=====
// 断言：静止 ≥30 帧后处理链停摆（钩子不再被调）而 sink 仍逐帧回发缓存帧；
// 门关闭（Agent 评估中语义）时不跳；参数版本变化重置；运动帧打断静止计数。
// 用法: bash tools/fxworker_skip_selftest.sh
#include "videofxworker.h"

#include <QImage>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

static int g_fail = 0;

static void check(const char *name, bool cond, int detail)
{
    std::printf("[%s] %s  (%d)\n", cond ? "PASS" : "FAIL", name, detail);
    if (!cond)
        ++g_fail;
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    VideoFxWorker w;
    std::atomic<int> hookCount { 0 };
    std::atomic<int> sinkCount { 0 };
    w.setProcessHook([&](const QImage &f, qint64) {
        ++hookCount;
        return f; // 恒等处理（跳帧判定的对象是"是否调用处理链"，不是处理结果）
    });
    w.setResultSink([&](const QImage &) { ++sinkCount; });
    w.setStillnessGate([] { return true; });
    VideoFx::Options opt;
    opt.vivid = { true, 50 };
    w.configure(opt);

    QImage frame(64, 64, QImage::Format_BGR888);
    frame.fill(QColor(90, 90, 90));

    // 提交一帧并等 sink 回调（逐帧同步，杜绝 latest-wins 丢帧造成的不确定）
    auto feed = [&](int n) {
        for (int i = 0; i < n; ++i) {
            const int want = sinkCount + 1;
            w.submit(frame, i * 33);
            const auto t0 = std::chrono::steady_clock::now();
            while (sinkCount < want && std::chrono::steady_clock::now() - t0
                                           < std::chrono::seconds(5))
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };

    // 阶段1：静止 40 帧 → 第 1 帧无参照（stillCount=0）+ 第 2..31 帧积累（stillCount 1..30，
    // 第 31 帧写缓存）→ 第 32 帧起复用缓存：真实处理 = 31 帧
    feed(40);
    check("阶段1：40 帧全部回发", sinkCount == 40, sinkCount);
    check("阶段1：仅前 31 帧真实处理（静态跳帧生效）", hookCount == 31, hookCount);

    // 阶段2：门关闭（Agent 评估中语义）+ 参数版本重置 → 恢复逐帧处理
    w.setStillnessGate([] { return false; });
    w.configure(opt); // 版本递增：缓存作废
    feed(10);
    check("阶段2：门关闭恢复逐帧处理", hookCount == 41, hookCount);
    check("阶段2：sink 连续计数", sinkCount == 50, sinkCount);

    // 阶段3：门恢复 → 需重新积累 31 静止帧才跳（版本重置过；重置同时清网格采样，
    // 重置后第 1 帧重建参照不计数，与阶段 1 的第 1 帧同理）
    w.setStillnessGate([] { return true; });
    feed(10);
    check("阶段3：重置后不立即跳帧", hookCount == 51, hookCount);
    feed(21); // 静止累计到第 31 帧（本段）→ 起跳，余下 10 帧复用
    check("阶段3：重新静止后恢复跳帧（处理停在 62）", hookCount == 62, hookCount);
    check("阶段3：sink 全程连续", sinkCount == 81, sinkCount);

    std::printf(g_fail ? "\n%d 项失败\n" : "\n全部通过\n", g_fail);
    return g_fail ? 1 : 0;
}
