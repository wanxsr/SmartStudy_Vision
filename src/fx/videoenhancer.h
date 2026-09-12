// ===== 实时画质增强滤镜(纯 C++/Qt)：鲜明增强(饱和度/对比度)与高斯降噪，逐帧处理供 QVideoSink 帧流调用。
#ifndef VIDEOENHANCER_H
#define VIDEOENHANCER_H

#include <QImage>

// 实时画质增强（纯 C++/Qt，逐帧处理，供 QVideoSink 帧流调用）。
// - vivid   ：对比度 + 饱和度微调（查表点运算，便宜）
// - denoise ：可分离 [1,2,1] 高斯，轻量去噪
// 算法刻意轻量，避免高清视频逐帧处理拖慢播放；后续可替换为更强实现。
namespace VideoFx {

struct Options
{
    bool vivid = false;
    bool denoise = false;
};

QImage apply(const QImage &src, const Options &opt);

} // namespace VideoFx

#endif // VIDEOENHANCER_H
