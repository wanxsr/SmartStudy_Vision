// ===== 实时画质增强（OpenCV 实现）：色彩鲜明 → 降噪(引导滤波) → 亮度(CLAHE+Gamma+去色带) → 锐化(运动自适应)。
//        逐帧处理，供 QVideoSink 帧流调用；由 VideoFxWorker 在后台线程执行（latest-wins）。
//        各段独立开关 + 强度 0~100；工作分辨率可随负载自适应（见 setWorkResolution）。
#ifndef VIDEOENHANCER_H
#define VIDEOENHANCER_H

#include <QImage>
#include <QString>

namespace VideoFx {

// 一个增强段：开关 + 强度 0~100（0 等效关闭，跳过该段以省时）
struct Stage
{
    bool on = false;
    int strength = 50;
};

struct Options
{
    Stage vivid;   // 色彩：对比度 + 饱和度（仿射点运算，SIMD）
    Stage denoise; // 降噪：快速引导滤波（全分辨率，边保持）
    Stage tone;    // 亮度：CLAHE(L通道) + 暗部优先提亮曲线（白底/高光不动）+ 暗部去色带
    Stage sharpen; // 锐化：unsharp mask（运动自适应抑制）

    // 课件模式（平坦亮底主导）：跳过 CLAHE——白底上 CLAHE 会放大压缩块产生"脏感"，
    // 只保留暗部 lift。发雾的课件（haze>0）由 Agent 侧不置此标志，CLAHE 仍是主药。
    bool skipClahe = false;

    bool anyOn() const { return vivid.on || denoise.on || tone.on || sharpen.on; }
};

// 返回增强后的帧（BGR888/RGB888 与输入同格式）；无任何段开启时原样返回。
// maxDim：工作长边覆盖值——-1（默认）用全局负载自适应档位（播放端），
// 0 = 不限分辨率（离线管线用：没有实时预算，4K 源也全分辨率处理）
QImage apply(const QImage &src, const Options &opt, int maxDim = -1);

// 参数 → 等价 FFmpeg 滤镜串（eq/hqdn3d/unsharp，映射与 apply 各段一致）。
// 实时链是 OpenCV 实现；此串用于状态提示/日志展示，导出端将来可直接复用。
QString toFfmpegChain(const Options &opt);

// ---- 负载自适应工作分辨率 ----
// 滤镜链的长边工作上限（默认 1920）。处理跟不上丢帧时由 VideoFxWorker 临时降到
// 1280（降质不降帧率），负载恢复后升回。线程安全（原子量）。
void setWorkResolution(int longSide);

// ---- 负载降级阶梯（2026-11-06）----
// 丢帧时优先砍"最贵且最致糊"的段而不是先降分辨率——保帧率同时保清晰度：
//   L0 全开 @工作档 1920
//   L1 砍降噪（引导滤波最贵，且是"发糊感"主要来源）
//   L2 工作档降 1280
//   L3 再砍锐化
//   L4 整链旁路（直通输出——播放器的底线是"不卡"，其次才是"更好看"）
// 升降级由 VideoFxWorker 按丢帧/连续无丢帧驱动；离线管线不受影响（不设级）。
void setDegradeLevel(int level);
int degradeLevel();
// 离线管线标记（画质审计 Bug2）：置真期间 apply 强制 L0——离线副本不受播放负载影响
void setOfflinePipeline(bool on);

} // namespace VideoFx

#endif // VIDEOENHANCER_H
