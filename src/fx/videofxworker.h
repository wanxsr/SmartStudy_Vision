// ===== 视频滤镜工作线程：最新帧优先(latest-wins)。
//        把逐像素滤镜从 GUI 线程挪到后台，处理期间再来新帧只保留最新一帧，
//        结果异步回传；GUI 永不因滤镜卡顿/假死。
#ifndef VIDEOFXWORKER_H
#define VIDEOFXWORKER_H

#include <QImage>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

class VideoFxWorker
{
public:
    VideoFxWorker();
    ~VideoFxWorker();

    // 以下在 GUI 线程调用
    void configure(bool vivid, bool denoise); // 改变滤镜开关(即时生效)
    void submit(const QImage &frame);         // 入队最新帧；处理中则只保留这一帧
    void setResultSink(const std::function<void(const QImage &)> &sink); // 结果在工作线程回调

private:
    void run();

    std::mutex m_mtx;
    std::condition_variable m_cv;
    QImage m_pending;
    bool m_has = false;
    bool m_stop = false;
    bool m_vivid = false;
    bool m_denoise = false;
    std::function<void(const QImage &)> m_sink;
    std::thread m_thread;
};

#endif // VIDEOFXWORKER_H
