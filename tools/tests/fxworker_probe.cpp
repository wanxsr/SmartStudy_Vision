// VideoFxWorker 实机跟帧探针：1080p 全开以 24fps 投喂 10s，统计完成/丢弃；
// 停止投喂后连发 10 帧测单帧耗时 → 判断自适应档位（1920≈61ms / 1280≈28ms）
#include "videofxworker.h"
#include "videoenhancer.h"
#include <QImage>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTimer>
#include <atomic>
#include <cstdio>
int main(int argc, char **argv)
{
    QCoreApplication a(argc, argv);
    std::atomic<int> done{0};
    VideoFxWorker worker;
    VideoFx::Options opt;
    opt.vivid.on = opt.denoise.on = opt.tone.on = opt.sharpen.on = true;
    opt.vivid.strength = opt.denoise.strength = opt.tone.strength = opt.sharpen.strength = 60;
    worker.configure(opt);
    worker.setResultSink([&done](const QImage &) { done.fetch_add(1); });

    QImage frame(1920, 1080, QImage::Format_BGR888);
    // 每帧不同纹理（真实感：渐变+噪声），让滤镜有实际计算量
    for (int y = 0; y < 1080; ++y)
        for (int x = 0; x < 1920; ++x)
            frame.setPixel(x, y, qRgb((x + y) % 256, (x * 7) % 256, (y * 3) % 256));

    const int kTotal = 240; // 24fps × 10s
    int submitted = 0;
    QElapsedTimer wall;
    wall.start();
    QTimer pace;
    QObject::connect(&pace, &QTimer::timeout, [&]() {
        if (submitted >= kTotal) {
            pace.stop();
            QTimer::singleShot(1500, [&]() { // 等尾巴处理完
                const int processed = done.load();
                std::printf("paced: submitted=%d done=%d dropped=%d (%.1f%%) wall=%.1fs\n",
                            submitted, processed, submitted - processed,
                            100.0 * (submitted - processed) / submitted,
                            wall.elapsed() / 1000.0);
                // 单帧耗时 → 推断当前自适应档位
                QElapsedTimer t;
                t.start();
                for (int i = 0; i < 10; ++i)
                    worker.submit(frame, i * 40);
                QTimer::singleShot(30000, [&]() {
                    const int n = done.load() - processed;
                    std::printf("unpaced10: %d frames in %.2fs => %.1f ms/帧\n", n,
                                30.0, n > 0 ? 30000.0 / n : -1);
                    std::printf(n >= 10 ? "VERDICT: 1920 档跟上了\n"
                                        : "VERDICT: 已降 1280 档或仍在处理\n");
                    QCoreApplication::exit(0);
                });
            });
            return;
        }
        worker.submit(frame, submitted * 41);
        ++submitted;
    });
    pace.start(41);
    return a.exec();
}
