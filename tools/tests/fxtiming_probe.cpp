// ===== 滤镜链分段时间探针（离线，链真实 videoenhancer.cpp + OpenCV）=====
// 目的：1920×1080 下分别测 vivid / denoise / tone / sharpen 单段与全开的每帧耗时，
// 为"1080p 全开 ≤40ms 实时线"的重构提供前后对比基准。
// 帧序列带运动（噪声相位随帧号变化），让运动自适应路径真实生效。
// 用法: bash tools/fxtiming_probe.sh
#include "videoenhancer.h"

#include <QImage>
#include <QElapsedTimer>
#include <QThread>

#include <cstdio>
#include <cstdlib>

namespace {

constexpr int kW = 1920, kH = 1080;
constexpr int kFrames = 60;

// 带纹理+噪声+渐变的合成帧（相位随帧号变 → 帧差非零 → 运动自适应真实生效）
QImage makeFrame(int phase)
{
    QImage img(kW, kH, QImage::Format_RGB888);
    const unsigned s = static_cast<unsigned>(phase) * 2654435761u;
    for (int y = 0; y < kH; ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < kW; ++x) {
            const int tx = (x * x / 97 + y / 3 + phase * 7) % 256;
            const unsigned r = (s ^ (unsigned)(x * 37) ^ (unsigned)(y * 91)) >> 5 & 31u;
            line[x * 3 + 0] = uchar(std::min(255, tx / 2 + 40 + int(r)));
            line[x * 3 + 1] = uchar(std::min(255, 200 - tx / 3 + int(r)));
            line[x * 3 + 2] = uchar(std::min(255, (x + y) / 8 + int(r)));
        }
    }
    return img;
}

double timeStage(const char *name, const VideoFx::Options &opt)
{
    VideoFx::setWorkResolution(1920);
    // 预热（工作区分配/JIT 路径/CLAHE 创建）
    for (int i = 0; i < 5; ++i)
        VideoFx::apply(makeFrame(i), opt);
    QElapsedTimer t;
    t.start();
    qint64 ns = 0;
    for (int i = 0; i < kFrames; ++i) {
        const QImage f = makeFrame(i);
        QElapsedTimer per;
        per.start();
        const QImage out = VideoFx::apply(f, opt);
        ns += per.nsecsElapsed();
        Q_UNUSED(out);
    }
    const double ms = ns / 1e6 / kFrames;
    std::printf("%-24s %7.2f ms/帧\n", name, ms);
    return ms;
}

} // namespace

int main()
{
    std::printf("OpenCV 线程数上限: %d（ideal=%d）\n",
                std::max(1, std::min(QThread::idealThreadCount() / 2, 4)),
                QThread::idealThreadCount());

    auto stageOpt = [](bool vivid, bool denoise, bool tone, bool sharpen) {
        VideoFx::Options o;
        o.vivid = { vivid, 50 };
        o.denoise = { denoise, 50 };
        o.tone = { tone, 50 };
        o.sharpen = { sharpen, 50 };
        return o;
    };

    const double v = timeStage("vivid 50%", stageOpt(true, false, false, false));
    const double d = timeStage("denoise 50%", stageOpt(false, true, false, false));
    const double tn = timeStage("tone 50%", stageOpt(false, false, true, false));
    const double sh = timeStage("sharpen 50%", stageOpt(false, false, false, true));
    const double all = timeStage("全开 50%", stageOpt(true, true, true, true));
    const double all100 = timeStage("全开 100%", [] {
        VideoFx::Options o;
        o.vivid = { true, 100 };
        o.denoise = { true, 100 };
        o.tone = { true, 100 };
        o.sharpen = { true, 100 };
        return o;
    }());
    std::printf("\n合计: 单段 %.1f + %.1f + %.1f + %.1f = %.1f | 全开50%% %.1f | 全开100%% %.1f\n",
                v, d, tn, sh, v + d + tn + sh, all, all100);
    const bool ok = all < 40.0;
    std::printf(ok ? "\n[达标] 1080p 全开 <40ms 实时线\n" : "\n[未达标] 1080p 全开 ≥40ms\n");
    return ok ? 0 : 1;
}
