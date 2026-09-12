#include "videofxworker.h"

#include "videoenhancer.h"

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

void VideoFxWorker::configure(bool vivid, bool denoise)
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_vivid = vivid;
    m_denoise = denoise;
}

void VideoFxWorker::submit(const QImage &frame)
{
    if (frame.isNull())
        return;
    std::lock_guard<std::mutex> lk(m_mtx);
    m_pending = frame; // 覆盖：只保留最新一帧
    m_has = true;
    m_cv.notify_one();
}

void VideoFxWorker::setResultSink(const std::function<void(const QImage &)> &sink)
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_sink = sink;
}

void VideoFxWorker::run()
{
    for (;;) {
        QImage job;
        bool vivid = false;
        bool denoise = false;
        std::function<void(const QImage &)> sink;
        {
            std::unique_lock<std::mutex> lk(m_mtx);
            m_cv.wait(lk, [this] { return m_has || m_stop; });
            if (m_stop && !m_has)
                break;
            if (!m_has)
                continue;
            job = m_pending;
            m_pending = QImage();
            m_has = false;
            vivid = m_vivid;
            denoise = m_denoise;
            sink = m_sink;
        }
        VideoFx::Options opt;
        opt.vivid = vivid;
        opt.denoise = denoise;
        const QImage out = VideoFx::apply(job, opt);
        if (sink)
            sink(out);
    }
}
