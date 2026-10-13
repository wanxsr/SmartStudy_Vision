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
    void submit(const QImage &frame, qint64 positionMs); // 入队最新帧（带播放位置）；处理中则只保留这一帧
    void setResultSink(const std::function<void(const QImage &)> &sink); // 结果在工作线程回调
    // 处理钩子（画质 Agent）：设置后 run() 走 hook 而非 VideoFx::apply；空 = 手动模式
    void setProcessHook(const std::function<QImage(const QImage &, qint64)> &hook);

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
    std::thread m_thread;
    // 负载自适应：submit 时上一帧未处理完即计一次丢帧；工作线程据此降/升工作分辨率
    // （降质不降帧率：1920 ↔ 1280，滞回防抖）
    std::atomic<int> m_drops { 0 };
    int m_cleanStreak = 0;
};

#endif // VIDEOFXWORKER_H
