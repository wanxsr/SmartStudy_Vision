// ===== 帧统计分析（画质 Agent 的感知/自检共用层）=====
// 对降采样后的帧做轻量统计，输出特征向量与 0~100 综合分。
// 感知（输入帧）与自检（增强后帧）共用同一套分析，保证评分口径一致。
// 纯函数、无状态、线程安全。
#ifndef FRAMEANALYZER_H
#define FRAMEANALYZER_H

#include <QImage>

namespace FrameAnalysis {

// ---- 老片发灰/发雾判定阈值（决策与评分共用的同一套口径）----
// 决策侧（enhanceagent decide）据此给出发雾主药；评分侧（compositeScore）据此
// 对仍发雾的帧扣分——消除"白卡增强了反而扣分"的评分盲区（2026-10-17）。
// 黑白内容不发雾 vivid 只提 tone 的约定也在决策侧，评分不区分色彩。
inline constexpr double kHazeBlackOk = 40.0;        // 黑位 ≤ 此值 = 黑够黑
inline constexpr double kHazeBlackAbsent = 150.0;   // 黑位 ≥ 此值 = 场景本无暗部（黑路不评分）
inline constexpr double kHazeWhiteOk = 225.0;       // 白位 ≥ 此值 = 白够白
inline constexpr double kHazeWhiteFull = 195.0;     // 白位 ≤ 此值 = 乳白拉满
inline constexpr double kHazeCardMedianLo = 195.0;  // 主体中位数低于此 = 普通中间调场景（卡路不触发）
inline constexpr double kHazeCardMedianOk = 235.0;  // 主体中位数 ≥ 此值 = 健康白卡（卡路不触发）
inline constexpr double kHazeCardMedianDull = 205.0; // 主体中位数 ≤ 此值 = 发闷拉满


// 4×4 分块统计（局部感知：识别局部过曝/背光等全局均值掩盖的问题）
struct BlockGrid
{
    float bright[16] = { 0 };  // 每块 Lab L 均值（0~255）
    float over[16] = { 0 };    // 每块过曝占比（0~1，L>250）
    float edge[16] = { 0 };    // 每块边缘密度（0~1，Sobel 梯度>阈值的像素占比）——平坦/文字判定
    float darkFrac = 0;        // 均值 <80 的块占比（0~1）——大面积背光/暗场
    float overFrac25 = 0;      // 过曝占比 >25% 的块占比（0~1）——局部过曝面积
};

// 一帧画面的统计特征（分析在 ≤320 长边的小图上进行，单帧 2~4ms 量级）
struct FrameFeatures
{
    double brightness = 0;        // 0~255 亮度均值（Lab L 通道）
    double contrast = 0;          // 0~128 亮度标准差（越高对比越强）
    double sharpness = 0;         // Laplacian 方差（越高越清晰）
    double noise = 0;             // 平坦区高频估计（越大噪点越多）
    double saturation = 0;        // 0~1 HSV 饱和度均值
    double overexposureRatio = 0; // 0~1 亮度 >250 的像素占比
    double colorfulRatio = 0;     // 0~1 彩色像素占比（S>50）；黑白内容≈0，供决策跳过饱和度调整

    // ---- 主区域感知（PPT 白底 + 画中画讲师等"全帧均值失真"场景的对症字段）----
    // 全帧统计被大面积白底绑架：白底把亮度/对比度均值带偏、文字边缘让全帧"显得清晰"。
    // screenFrac 为像素级近白覆盖率；contentBright/Contrast 只统计"信息区"
    // （20≤L<200 的像素：排除近白与近黑文字）——讲师窗/实物的真实读数，白底不参与。
    double screenFrac = 0;      // 0~1 近白像素占比（L>200）——PPT 白底/浅底主导度
    double flatFrac = 0;        // 0~1 平坦块占比（块边缘密度极低）——无内容区（信息性字段）
    double textEdgeFrac = 0;    // 0~1 高边缘密度块占比——文字/线条密度（课件特征）
    double contentBright = 0;   // 信息区像素的 L 均值——讲师窗/实物的真实亮度
    double contentContrast = 0; // 信息区像素的 L 标准差——信息区真实对比度

    // ---- 老片"发灰/发雾"感知（褪色胶片/磁带数字化的主诉：黑位抬升+白位发闷，全片蒙灰）----
    // 分位在剔除上下左右近黑边（letterbox）后的内容区统计——黑边占住动态范围两端时
    // 全局分位永远"健康"，褪色画面测不出来。黑白内容（无色彩）场景黑位≈背景亮度属正常，
    // 决策侧按 blackLevel 是否落在"有暗部"区间区分，不在测量侧硬判。
    double blackLevel = 0;      // 内容区 L 的 ~1% 分位（0~255）：黑位。发灰时显著抬高（健康 0~40）
    double medianLevel = 0;     // 内容区 L 的中位数：大面积浅底（白卡/白板）发闷时的主体读数
    double whiteLevel = 255;    // 内容区 L 的 ~99% 分位：白位。乳白/发闷时明显压低（健康 235+）
    double sampleRatio = 1.0;   // 分析图长边 / 源帧长边（0~1]：≈1 = 低分辨率源近原生采样，
                                // 压缩伪细节会虚高 sharpness（决策侧锐化门按此归一）

    // ---- 退化类型检测（"附着→检测→重附着→停止"闭环的检测维度，2026-11-06）----
    // 全局统计只回答"离理想区间多远"，这三项回答"坏在哪、该用哪把刀"：
    // 块效应/模糊决定降噪与锐化的分工，色偏先只做感知上报（执行层尚无 WB 模块）。
    double blockiness = 0;      // 0~1 压缩块效应强度：网格边界梯度聚集度（640px 专用分析图，
                                // 320px 主图会把 16px 块降到亚像素级测不了）
    double blur = 0;            // 0~1 模糊度：边缘峰值梯度衰减（糊边把窄高峰摊成矮宽坡）；
                                // 0 = 清晰或无可测边缘（纯色/渐变画面不据此锐化）
    double colorCast = 0;       // 0~1 色偏强度：信息区 Lab a/b 均值偏离中性轴（|Δa|≈20 为可见）
};

// 分析一帧（内部降采样）；blocks 非空时同时输出 4×4 分块统计。
// 空帧返回默认特征
FrameFeatures analyze(const QImage &frame, BlockGrid *blocks = nullptr);

// 综合分 0~100：各特征对理想区间的贴近度加权，再扣噪点/过曝惩罚。
// 发雾帧额外扣发雾分（hazeLevel），浅底主导帧的"白场占比"不再按过曝惩罚。
// 感知用不上它（感知只取特征），自检与状态机的稳定判定使用。
double compositeScore(const FrameFeatures &f);

// 发雾程度 [0,1]：黑路（黑位抬而未黑）/白路（白位发闷）/卡路（褪色白卡）三路取最大，
// 与决策侧三路完全同式——评分与决策对"什么是发雾"永远口径一致。
double hazeLevel(const FrameFeatures &f);

} // namespace FrameAnalysis

#endif // FRAMEANALYZER_H
