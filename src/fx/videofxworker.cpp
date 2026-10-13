#include "videofxworker.h"

#include "videoenhancer.h"

#include <atomic>

namespace {
// 丢帧滞回：一个处理周期内 ≥2 次丢帧 → 降到 1280 工作档；
// 连续 90 帧无丢帧 → 升回 1920（约 3 秒，避免来回抖动）
constexpr int kDropThreshold = 2;
constexpr int kRestoreCleanFrames = 90;
} // namespace

VideoFxWorker::VideoFxWorker()
{
    m_thread = std::thread([this] { run(); });
}

VideoFxWorker::~VideoFxWorker()
{
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_stop = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void VideoFxWorker::configure(const VideoFx::Options &opt)
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_opt = opt;
}

void VideoFxWorker::submit(const QImage &frame, qint64 positionMs)
{
    if (frame.isNull())
        return;
    std::lock_guard<std::mutex> lk(m_mtx);
    if (m_has) // 上一帧还在队列里被覆盖 = 一次丢帧（负载信号）
        m_drops.fetch_add(1, std::memory_order_relaxed);
    m_pending = frame; // 覆盖：只保留最新一帧
    m_pendingPos = positionMs;
    m_has = true;
    m_cv.notify_one();
}

void VideoFxWorker::setResultSink(const std::function<void(const QImage &)> &sink)
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_sink = sink;
}

void VideoFxWorker::setProcessHook(const std::function<QImage(const QImage &, qint64)> &hook)
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_hook = hook;
}

void VideoFxWorker::run()
{
    for (;;) {
        QImage job;
        qint64 pos = 0;
        VideoFx::Options opt;
        std::function<void(const QImage &)> sink;
        std::function<QImage(const QImage &, qint64)> hook;
        {
            std::unique_lock<std::mutex> lk(m_mtx);
            m_cv.wait(lk, [this] { return m_has || m_stop; });
            if (m_stop && !m_has)
                break;
            if (!m_has)
                continue;
            job = m_pending;
            m_pending = QImage();
            pos = m_pendingPos;
            m_pendingPos = 0;
            m_has = false;
            opt = m_opt;
            sink = m_sink;
            hook = m_hook;
        }
        // Agent 钩子优先（感知→决策→约束→执行→自检都在钩子内）；空钩子=手动固定参数
        const QImage out = hook ? hook(job, pos) : VideoFx::apply(job, opt);

        // 负载自适应：丢帧多 → 降低工作分辨率（降质不降帧率）；持续无丢帧 → 升回
        const int drops = m_drops.exchange(0, std::memory_order_relaxed);
        if (drops >= kDropThreshold) {
            VideoFx::setWorkResolution(1280);
            m_cleanStreak = 0;
        } else if (++m_cleanStreak > kRestoreCleanFrames) {
            VideoFx::setWorkResolution(1920);
        }

        if (sink)
            sink(out);
    }
}
