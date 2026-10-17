#include "frameanalyzer.h"

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <vector>

// ===== 帧统计分析实现 =====
// 全部统计在降采样小图上完成（320 长边）：质量评估不需要全分辨率，
// 小图让感知+自检两趟分析合计控制在几毫秒，不挤占滤镜链的处理预算。

namespace {

// 分析图长边上限
constexpr int kAnalysisDim = 320;

// ---- 分块分类阈值（边缘密度基于 320px 小图的 Sobel 幅度）----
constexpr double kFlatEdgeDensity = 0.05; // 块内边缘像素占比低于此 → 平坦块（白底/纯色区）
constexpr double kTextEdgeDensity = 0.25; // 块内边缘像素占比高于此 → 文字/线条密集块
constexpr double kMinContentPixels = 0.02; // 信息区像素占比低于此（整屏近白/近黑）→ 退回全帧值

// 综合分的理想区间（与 enhanceagent 决策用的区间保持一致）：
// 亮度适中偏亮、对比充分、饱和适中、清晰度越高越好
constexpr double kIdealBrightLo = 100.0, kIdealBrightHi = 170.0;
constexpr double kIdealContrastLo = 40.0, kIdealContrastHi = 90.0;
constexpr double kIdealSatLo = 0.20, kIdealSatHi = 0.55;
constexpr double kSharpFull = 350.0;      // Laplacian 方差达到即视为足够清晰
constexpr double kNoisePenaltyW = 4.0;    // 噪点惩罚系数（|∇|均值×4）
constexpr double kOverexpPenaltyW = 500.0; // 过曝惩罚系数（3% → 15 分）
constexpr double kHazePenaltyW = 12.0;    // 发雾惩罚权重（发雾拉满 → 扣 12 分）

// 浅底主导帧（白卡/白板/纸面）的过曝豁免门控：
//   median ≤150        → 普通场景，高 L 占比是真过曝（天空/灯），全罚；
//   median 150~180     → 线性过渡到豁免；
//   median 180~246     → 浅底主导：白本就是 250+，高 L 占比是"正确终态"，不罚——
//                        这是"白卡增强后被扣分"盲区的根因（提亮把更多像素推过 250）；
//   median 246~254     → 近乎整屏纯白（无信息），线性恢复全罚（亮度/对比项此时也归零）。
double overexpScaleFor(double medianLevel)
{
    if (medianLevel <= 150.0)
        return 1.0;
    if (medianLevel < 180.0)
        return 1.0 - (medianLevel - 150.0) / 30.0;
    if (medianLevel < 246.0)
        return 0.0;
    if (medianLevel < 254.0)
        return (medianLevel - 246.0) / 8.0;
    return 1.0;
}

// 梯形打分：lo1~hi1 之间得满分，向两侧线性衰减到 lo0/hi0 处为 0
double trapezoid(double v, double lo0, double lo1, double hi1, double hi0)
{
    if (v <= lo0 || v >= hi0)
        return 0.0;
    if (v < lo1)
        return 100.0 * (v - lo0) / (lo1 - lo0);
    if (v > hi1)
        return 100.0 * (hi0 - v) / (hi0 - hi1);
    return 100.0;
}

} // namespace

namespace FrameAnalysis {

FrameFeatures analyze(const QImage &frame, BlockGrid *blocks)
{
    FrameFeatures f;
    if (frame.isNull())
        return f;

    // 先降采样再转 BGR888（与 cv::Mat CV_8UC3 布局一致，零拷贝包装）
    QImage small = frame;
    if (qMax(small.width(), small.height()) > kAnalysisDim)
        small = small.scaled(kAnalysisDim, kAnalysisDim, Qt::KeepAspectRatio,
                             Qt::FastTransformation);
    small = small.convertToFormat(QImage::Format_BGR888);
    cv::Mat bgr(small.height(), small.width(), CV_8UC3, small.bits(), small.bytesPerLine());

    // Lab 的 L 通道：亮度/对比度/锐度/过曝共用
    cv::Mat lab;
    cv::cvtColor(bgr, lab, cv::COLOR_BGR2Lab);
    std::vector<cv::Mat> labCh;
    cv::split(lab, labCh);
    const cv::Mat &L = labCh[0];

    cv::Scalar mean, stdv;
    cv::meanStdDev(L, mean, stdv);
    f.brightness = mean[0];
    f.contrast = stdv[0];
    f.overexposureRatio =
        static_cast<double>(cv::countNonZero(L > 250)) / static_cast<double>(L.total());
    f.sampleRatio = static_cast<double>(std::max(small.width(), small.height()))
                    / static_cast<double>(std::max(frame.width(), frame.height()));

    // 锐度：Laplacian 方差（越大边缘越锐利）
    cv::Mat lap;
    cv::Laplacian(L, lap, CV_64F);
    cv::meanStdDev(lap, mean, stdv);
    f.sharpness = stdv[0] * stdv[0];

    // 噪点：平坦区（Sobel 梯度小）里的 |Laplacian| 均值——边缘区域的梯度不算噪声
    cv::Mat gx, gy;
    cv::Sobel(L, gx, CV_16S, 1, 0, 3);
    cv::Sobel(L, gy, CV_16S, 0, 1, 3);
    cv::Mat mag;
    cv::addWeighted(cv::abs(gx), 1.0, cv::abs(gy), 1.0, 0, mag, CV_16S);
    cv::Mat mag8;
    cv::convertScaleAbs(mag, mag8); // CV_16S → CV_8U（饱和到 255，够掩码用）
    cv::Mat flat;
    cv::threshold(mag8, flat, 12, 255, cv::THRESH_BINARY_INV); // 梯度小 → 平坦区掩码(CV_8U)
    cv::Mat lapAbs;
    cv::convertScaleAbs(lap, lapAbs); // |Laplacian|
    cv::Scalar s3 = cv::mean(lapAbs, flat);
    f.noise = cv::countNonZero(flat) > 0 ? s3[0] : 0.0;

    // 饱和度：HSV 的 S 通道均值；彩色像素占比（黑白内容判定用）
    cv::Mat hsv;
    cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);
    std::vector<cv::Mat> hsvCh;
    cv::split(hsv, hsvCh);
    f.saturation = cv::mean(hsvCh[1])[0] / 255.0;
    f.colorfulRatio =
        static_cast<double>(cv::countNonZero(hsvCh[1] > 50)) / static_cast<double>(hsvCh[1].total());

    // 4×4 分块统计：识别全局均值掩盖的局部问题（背光/半屏过曝等）+ 文字密度/平坦块
    if (blocks) {
        const int bw = L.cols / 4, bh = L.rows / 4;
        int darkBlocks = 0, overBlocks = 0, flatBlocks = 0, textBlocks = 0;
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                const cv::Rect roi(bx * bw, by * bh, (bx + 1 == 4) ? L.cols - bx * bw : bw,
                                   (by + 1 == 4) ? L.rows - by * bh : bh);
                const cv::Mat blk = L(roi);
                const cv::Scalar bm = cv::mean(blk);
                const double bo =
                    static_cast<double>(cv::countNonZero(blk > 250)) / static_cast<double>(blk.total());
                // 边缘密度：复用上方 Sobel 幅度图（阈值 12 与平坦区掩码同口径）
                const cv::Mat blkMag = mag8(roi);
                const double ed = static_cast<double>(cv::countNonZero(blkMag > 12))
                                  / static_cast<double>(blkMag.total());
                const int idx = by * 4 + bx;
                blocks->bright[idx] = static_cast<float>(bm[0]);
                blocks->over[idx] = static_cast<float>(bo);
                blocks->edge[idx] = static_cast<float>(ed);
                if (bm[0] < 80.0)
                    ++darkBlocks;
                if (bo > 0.25)
                    ++overBlocks;
                if (ed < kFlatEdgeDensity)
                    ++flatBlocks;
                if (ed > kTextEdgeDensity)
                    ++textBlocks; // 文字/线条密集块
            }
        }
        blocks->darkFrac = darkBlocks / 16.0;
        blocks->overFrac25 = overBlocks / 16.0;
        f.flatFrac = flatBlocks / 16.0;
        f.textEdgeFrac = textBlocks / 16.0;
    }

    // 主区域感知（像素级，块级分类会被文字点污染——含一行字的白底块边缘密度即超阈值）：
    //   screenFrac  = 近白像素占比（PPT 白底/浅底的覆盖率）
    //   contentBright/Contrast = 信息区（20≤L<200，排除近白与近黑）的真实亮度/对比度——
    //   讲师暗窗/实物的读数不再被白底平均，黑色文字（画面本就应有）也不参与拉低
    {
        f.screenFrac = static_cast<double>(cv::countNonZero(L > 200))
                       / static_cast<double>(L.total());
        cv::Mat contentMask;
        cv::inRange(L, cv::Scalar(20), cv::Scalar(199), contentMask);
        const double contentPixels = static_cast<double>(cv::countNonZero(contentMask));
        if (contentPixels >= static_cast<double>(L.total()) * kMinContentPixels) {
            cv::Scalar cm, cs;
            cv::meanStdDev(L, cm, cs, contentMask);
            f.contentBright = cm[0];
            f.contentContrast = cs[0];
        } else {
            // 信息像素不足（整屏近白/近黑）：退回全帧值，决策语义不变
            f.contentBright = f.brightness;
            f.contentContrast = f.contrast;
        }
    }

    // 老片发灰/发雾感知：剔除上下左右近黑边（letterbox）后取 L 的 1%/50%/99% 分位。
    // 黑边是纯黑、占住动态范围两端，不剔除则褪色画面的黑白位永远"看似健康"；
    // 剔除后若内容不足半幅（极端宽黑边/整屏近黑），回退全帧避免病态统计。
    {
        cv::Mat rowMean, colMean;
        cv::reduce(L, rowMean, 1, cv::REDUCE_AVG); // M×1：每行均值（横黑边检测）
        cv::reduce(L, colMean, 0, cv::REDUCE_AVG); // 1×N：每列均值（竖黑边检测）
        const auto meanAt = [](const cv::Mat &m, int i) {
            return m.rows == 1 ? m.at<uchar>(0, i) : m.at<uchar>(i, 0);
        };
        int top = 0;
        while (top < L.rows && meanAt(rowMean, top) < 16)
            ++top;
        int bottom = L.rows - 1;
        while (bottom > top && meanAt(rowMean, bottom) < 16)
            --bottom;
        int left = 0;
        while (left < L.cols && meanAt(colMean, left) < 16)
            ++left;
        int right = L.cols - 1;
        while (right > left && meanAt(colMean, right) < 16)
            --right;
        const bool stripOk = (bottom - top + 1) >= L.rows / 2 && (right - left + 1) >= L.cols / 2;
        const cv::Mat content = stripOk ? L(cv::Rect(left, top, right - left + 1,
                                                      bottom - top + 1))
                                        : L;

        int hist[256] = { 0 };
        for (int y = 0; y < content.rows; ++y) {
            const uchar *p = content.ptr<uchar>(y);
            for (int x = 0; x < content.cols; ++x)
                ++hist[p[x]];
        }
        const double total = static_cast<double>(content.total());
        const double loTarget = std::max(1.0, total * 0.01);
        const double hiTarget = std::max(1.0, total * 0.99);
        const double midTarget = total * 0.50;
        double cum = 0;
        int p1 = 0, p50 = 0, p99 = 255;
        for (int v = 0; v < 256; ++v) {
            cum += hist[v];
            if (p1 == 0 && cum >= loTarget)
                p1 = v;
            if (p50 == 0 && cum >= midTarget)
                p50 = v;
            if (cum >= hiTarget) {
                p99 = v;
                break;
            }
        }
        f.blackLevel = p1;
        f.medianLevel = p50;
        f.whiteLevel = p99;
    }

    return f;
}

double hazeLevel(const FrameFeatures &f)
{
    // 与决策侧（enhanceagent decide 发灰/发雾检测）完全同式的三路判定：
    // 黑路：黑位抬而未黑（灰黑）——仅当场景确有暗部且未到"整屏无黑"；
    // 白路：白位不够白（乳白感）；
    // 卡路：整屏浅底（中位数进入白卡区间）且主体不够白——褪色白卡两端分位都
    //       "看似健康"，只有中位数暴露发闷（健康白卡的白位 ≥245 已由门槛保证）。
    double haze = 0.0;
    if (f.blackLevel > kHazeBlackOk && f.blackLevel < kHazeBlackAbsent) {
        haze = std::min(1.0, (f.blackLevel - kHazeBlackOk)
                                 / (kHazeBlackAbsent - kHazeBlackOk));
    }
    if (f.whiteLevel < kHazeWhiteOk) {
        haze = std::max(haze, std::min(1.0, (kHazeWhiteOk - f.whiteLevel)
                                                / (kHazeWhiteOk - kHazeWhiteFull)));
    }
    if (f.medianLevel >= kHazeCardMedianLo && f.medianLevel < kHazeCardMedianOk
        && f.whiteLevel >= 245.0) {
        haze = std::max(haze, std::min(1.0, (kHazeCardMedianOk - f.medianLevel)
                                                / (kHazeCardMedianOk - kHazeCardMedianDull)));
    }
    return haze;
}

double compositeScore(const FrameFeatures &f)
{
    // 亮度/对比度按"信息区"口径评估（与决策的 contentBright/Contrast 同源）：
    // 白底主导画面（课件录屏）提亮讲师暗窗时，全帧均值会变得更亮——全帧口径下这是
    // "恶化"、信息区口径下才是"改善"。信息字段在无分块/整屏近白时已退回全帧值。
    const double bright = trapezoid(f.contentBright, 30.0, kIdealBrightLo, kIdealBrightHi, 235.0);
    const double contrast = trapezoid(f.contentContrast, 10.0, kIdealContrastLo, kIdealContrastHi,
                                      120.0);
    const double sharp = 100.0 * std::min(1.0, f.sharpness / kSharpFull);
    const double sat = trapezoid(f.saturation, 0.02, kIdealSatLo, kIdealSatHi, 0.85);

    // 加权求和后扣三项惩罚（噪点/过曝最多各扣 25 分，发雾最多扣 12 分，避免单项一票否决）。
    // 过曝惩罚带浅底门控：白卡/白板提亮后白场占比上升是"变好了"，不再倒扣（评分盲区修复）。
    double score = 0.30 * bright + 0.30 * contrast + 0.20 * sharp + 0.20 * sat;
    score -= std::min(25.0, f.noise * kNoisePenaltyW);
    score -= std::min(25.0, f.overexposureRatio * kOverexpPenaltyW)
             * overexpScaleFor(f.medianLevel);
    score -= std::min(12.0, hazeLevel(f) * kHazePenaltyW);
    return std::clamp(score, 0.0, 100.0);
}

} // namespace FrameAnalysis
