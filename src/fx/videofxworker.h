// ===== 视频滤镜工作线程：最新帧优先(latest-wins)。
//        把逐帧增强从 GUI 线程挪到后台，处理期间再来新帧只保留最新一帧，
//        结果异步回传；GUI 永不因滤镜卡顿/假死（处理跟不上时自动丢帧）。
//        处理路径二选一：手动模式直通 VideoFx::apply(固定参数)；
//        画质 Agent 模式经 setProcessHook 装入 EnhanceAgent（感知→决策→约束→执行→自检）。
#ifndef VIDEOFXWORKER_H
#define VIDEOFXWORKER_H

#include "videoenhancer.h"

#include <QImage>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

#include <atomic>

class VideoFxWorker
{
public:
    VideoFxWorker();
    ~VideoFxWorker();

    // 以下在 GUI 线程调用
    void configure(const VideoFx::Options &opt); // 改变各段开关/强度(即时生效，手动模式)
    void resetForNewMedia(); // 换片：清静止跳帧缓存（上片收敛帧不得带进新片）
    void submit(const QImage &frame, qint64 positionMs); // 入队最新帧（带播放位置）；处理中则只保留这一帧
    void setResultSink(const std::function<void(const QImage &)> &sink); // 结果在工作线程回调
    // 处理钩子（画质 Agent）：设置后 run() 走 hook 而非 VideoFx::apply；空 = 手动模式
    void setProcessHook(const std::function<QImage(const QImage &, qint64)> &hook);
    // 静态跳帧的允许门（工作线程每帧询问）：智能模式下应返回「Agent 已锁定」——
    // 评估中不跳（Agent 需要逐帧样本收敛）；手动模式恒 true。空 = 允许
    void setStillnessGate(const std::function<bool()> &gate);

private:
    void run();

    std::mutex m_mtx;
    std::condition_variable m_cv;
    QImage m_pending;
    qint64 m_pendingPos = 0; // 入队帧的播放位置（Agent 重点片段判定用）
    bool m_has = false;
    bool m_stop = false;
    VideoFx::Options m_opt;
    std::function<void(const QImage &)> m_sink;
    std::function<QImage(const QImage &, qint64)> m_hook;
    std::function<bool()> m_stillGate;
    // 静态跳帧状态（仅工作线程触碰）：32×32 网格采样帧差判静止，
    // 连续静止 ≥kStillSkipFrames 且参数未变 → 直接复用上帧输出（该段处理成本归零）
    QByteArray m_prevSamples; // 上帧网格采样（每点 1 字节 G 通道）
    QImage m_lastOut;         // 静止段收敛后的输出缓存
    int m_stillCount = 0;
    quint64 m_paramsVersion = 0;   // GUI 线程 configure/setProcessHook 时递增
    quint64 m_seenParamsVersion = 0;
    std::thread m_thread;
    // 负载自适应：submit 时上一帧未处理完即计一次丢帧；工作线程据此驱动降级阶梯
    // （L1 砍降噪 → L2 降 1280 → L3 砍锐化 → L4 整链旁路，滞回防抖，逐级恢复）
    std::atomic<int> m_drops { 0 };
    int m_cleanStreak = 0;
    int m_degrade = 0; // 当前降级级数（仅工作线程触碰）
};

#endif // VIDEOFXWORKER_H
