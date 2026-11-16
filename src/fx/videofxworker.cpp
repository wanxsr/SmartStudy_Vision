#include "videofxworker.h"

#include "videoenhancer.h"

#include <atomic>
#include <algorithm>

namespace {
// 丢帧滞回：一个处理周期内 ≥2 次丢帧 → 降到 1280 工作档；
// 连续 90 帧无丢帧 → 升回 1920（约 3 秒，避免来回抖动）
constexpr int kDropThreshold = 2;
constexpr int kRestoreCleanFrames = 90;
// 静态跳帧：连续静止 ≥30 帧（约 1 秒@30fps）且参数未变才复用输出——
// 留给时域降噪前 30 帧收敛（越跳越干净之后停在这帧最干净的画面上）
constexpr int kStillSkipFrames = 30;
// 32×32 网格采样的帧差均值低于此（0~255）视为静止（噪声底以下）
constexpr double kStillMeanDiff = 1.5;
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
    ++m_paramsVersion; // 参数变了：静止复用缓存作废（工作线程检测到版本变化即重置）
}

void VideoFxWorker::resetForNewMedia()
{
    std::lock_guard<std::mutex> lk(m_mtx);
    // 换片：上片的静止跳帧状态（收敛输出帧/网格采样/静止计数）对新片毫无意义——
    // 若新片首场景在网格采样上与旧帧恰好近似，会把旧片画面当"静止收敛帧"推给新片。
    // bump 版本号即可：工作线程检测到版本变化即清 m_stillCount/m_lastOut/m_prevSamples 链
    ++m_paramsVersion;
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
    ++m_paramsVersion; // 钩子（Agent 实例/模式）变了：静止复用缓存作废
}

void VideoFxWorker::setStillnessGate(const std::function<bool()> &gate)
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_stillGate = gate;
}

// 32×32 网格采样（每点取 G 通道 1 字节，跳像素直读、不转格式不缩放，微秒级）：
// 均值差低于 kStillMeanDiff 判静止。噪声让静止画面也有 ±几级的抖动，门限按噪声底放宽。
static bool sampleFrame(const QImage &f, QByteArray &out)
{
    if (f.isNull() || f.width() < 32 || f.height() < 32)
        return false;
    if (f.depth() != 24 && f.depth() != 32)
        return false; // 只支持 QVideoFrame.toImage 产出的 24/32 位格式（G 通道偏移 1）
    out.resize(32 * 32);
    for (int y = 0; y < 32; ++y) {
        const int sy = (y + 0.5) * f.height() / 32.0;
        const uchar *line = f.constScanLine(sy);
        const int bpp = f.depth() == 32 ? 4 : 3;
        for (int x = 0; x < 32; ++x) {
            const int sx = (x + 0.5) * f.width() / 32.0;
            // G 通道：RGB888(x*3+1) / ARGB32(x*4+1) 都在偏移 1
            out[y * 32 + x] = char(line[sx * bpp + 1]);
        }
    }
    return true;
}

void VideoFxWorker::run()
{
    for (;;) {
        QImage job;
        qint64 pos = 0;
        VideoFx::Options opt;
        std::function<void(const QImage &)> sink;
        std::function<QImage(const QImage &, qint64)> hook;
        std::function<bool()> stillGate;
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
            stillGate = m_stillGate;
        }

        // 参数版本变化（configure/setProcessHook/resetForNewMedia 被调用过）：静止
        // 复用缓存作废（换片时旧片的采样/收敛帧/计数一并清掉）
        if (m_seenParamsVersion != m_paramsVersion) {
            m_seenParamsVersion = m_paramsVersion;
            m_stillCount = 0;
            m_lastOut = QImage();
            m_prevSamples.clear();
        }

        // ---- 静态跳帧（第一梯队⑧）：画面静止 + 参数未变 + 门放行 → 复用上帧输出 ----
        // 网格采样帧差几微秒；静止段（讲座静听）增强链处理成本归零（CPU/电池友好）。
        // 门：智能模式=Agent 已锁定（评估中不跳，Agent 需逐帧样本收敛）；手动=恒允许。
        QByteArray samples;
        const bool sampled = sampleFrame(job, samples)
                             && samples.size() == m_prevSamples.size();
        double meanDiff = 255.0;
        if (sampled) {
            qint64 acc = 0;
            const uchar *a = reinterpret_cast<const uchar *>(samples.constData());
            const uchar *b = reinterpret_cast<const uchar *>(m_prevSamples.constData());
            for (int i = 0; i < samples.size(); ++i)
                acc += std::abs(int(a[i]) - int(b[i]));
            meanDiff = double(acc) / samples.size();
        }
        m_prevSamples = samples;
        const bool still = sampled && meanDiff < kStillMeanDiff;
        const bool gateOk = !stillGate || stillGate();
        if (!still)
            m_stillCount = 0;
        else if (m_stillCount < kStillSkipFrames * 2)
            ++m_stillCount; // 封顶防溢出；跳帧段不重复计数意义不大

        if (still && m_stillCount > kStillSkipFrames && !m_lastOut.isNull() && gateOk) {
            // 复用收敛帧：跳过整条处理链（含 Agent 钩子——锁定态下输出本就恒定）
            if (sink)
                sink(m_lastOut);
            // 秒回即视为无丢帧（尽快升回 1920 档）；计数封顶防长时间静止段整型溢出
            m_cleanStreak = std::min(m_cleanStreak + kRestoreCleanFrames,
                                     kRestoreCleanFrames * 2);
            continue;
        }

        // Agent 钩子优先（感知→决策→约束→执行→自检都在钩子内）；空钩子=手动固定参数
        const QImage out = hook ? hook(job, pos) : VideoFx::apply(job, opt);

        // 静止段的第 kStillSkipFrames 帧：把时域降噪已收敛的输出缓存下来供跳帧复用
        if (still && m_stillCount == kStillSkipFrames && gateOk)
            m_lastOut = out;

        // 负载降级阶梯（2026-11-06）：丢帧优先砍"最贵且最致糊"的段，不先降分辨率——
        // 保帧率同时保清晰度。L1 砍降噪 → L2 工作档降 1280 → L3 再砍锐化 → L4 整链旁路。
        // 逐级恢复（每级一个观察期，防一个恢复期连跳多级）；静止段秒回帧会让
        // cleanStreak 快速累积、自然逐级回升。工作分辨率由 setDegradeLevel 级联管理。
        const int drops = m_drops.exchange(0, std::memory_order_relaxed);
        if (drops >= kDropThreshold) {
            if (m_degrade < 4) {
                ++m_degrade;
                VideoFx::setDegradeLevel(m_degrade);
            }
            m_cleanStreak = 0;
        } else if (++m_cleanStreak > kRestoreCleanFrames && m_degrade > 0) {
            --m_degrade;
            VideoFx::setDegradeLevel(m_degrade);
            m_cleanStreak = 0;
        }

        if (sink)
            sink(out);
    }
}
