#include "videoenhancer.h"

#include <QStringList>
#include <QThread>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <atomic>

// ===== 实时画质增强（OpenCV）=====
// 链路与顺序（先去噪、再拉对比/亮度、最后锐化——避免 CLAHE/锐化放大噪点）：
//   ① vivid   色彩：对比度+饱和度。仿射运算 out = A*c + B*gray + C，
//             用 cv 矩阵算子（SIMD）替代旧逐像素标量循环。
//   ② denoise 快速引导滤波（自引导，统计在 1/2 采样图上计算再上采样——"fast guided
//             filter"经典做法）：全分辨率边保持降噪，替代旧"半分辨率双边"，
//             速度相近但细节更好（无上采样糊化）。**运动自适应**：运动越大降噪越轻，
//             防运动区压缩涂抹被抹成拖影幻影（板书+人像场景）。
//   ③ tone    亮度：CLAHE 只作用于 LAB 的 L 通道；暗部优先提亮曲线（shadow-weighted
//             lift：L≤60 满权重平滑衰减到 L≈180 归零，白底/高光不动）；暗部(L<100)加
//             4×4 拜耳抖动去色带（仅 tone 开启时）。
//   ④ sharpen unsharp mask。运动自适应：小图帧差"变化像素占比"估计运动水平（对
//             小窗动作敏感），运动越大锐化幅度越低（静止区细节、运动区防闪烁）。
//             差值阈值防噪声放大。
// 强度 0~100 由设置页/画质 Agent 给定；调用方（VideoFxWorker）已保证 latest-wins。
// 中间缓冲全部经 thread_local 工作区复用（单工作线程），避免每帧反复分配。

namespace {

// 默认滤镜工作长边上限（4K 源压到该尺寸处理）；可被负载自适应调低
constexpr int kDefaultWorkDim = 1920;
std::atomic<int> s_workDim { kDefaultWorkDim };

inline int clamp8(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

QImage toBgr888(const QImage &src)
{
    // BGR888 与 cv::Mat(CV_8UC3) 内存布局一致，后续可零拷贝包装
    return src.format() == QImage::Format_BGR888
               ? src
               : src.convertToFormat(QImage::Format_BGR888);
}

// ---- 线程工作区：复用中间缓冲（单工作线程，thread_local 无锁）----
struct FxWorkspace
{
    cv::Size size;
    // vivid
    cv::Mat gray1, gray3, tmp3, tmp16, exc16; // tmp3 降噪混合复用；tmp16/exc16 高光软肩
    std::vector<cv::Mat> ch16;
    cv::Mat diff16, prod16, out16, abs8, mask8, inv8, blur8;
    // 降噪（快速引导滤波：统计 1/2 采样 float；上采样与应用 8U 整数，省带宽）
    cv::Mat ch[3], den[3], half[3];
    cv::Mat halfF, meanF, sqF, varF, aF, bF, aHalf8, bHalf8, aFull8, bFull8, m16, q8;
    // 运动估计
    cv::Mat curSmall, diffSmall;
    bool hasPrevSmall = false;
    float motionEma = 0.0f;
    // 亮度去色带
    cv::Mat bayer, darkMask;
    cv::Size bayerSize;

    void ensure(const cv::Size &sz)
    {
        if (size == sz)
            return;
        size = sz;
        gray1.create(sz, CV_8U);
        gray3.create(sz, CV_8UC3);
        tmp3.create(sz, CV_8UC3);
        tmp16.create(sz, CV_16SC3);
        exc16.create(sz, CV_16S);
        ch16.resize(3);
        for (int i = 0; i < 3; ++i)
            ch16[i].create(sz, CV_16S);
        blur8.create(sz, CV_8UC3);
        diff16.create(sz, CV_16S);
        prod16.create(sz, CV_16S);
        out16.create(sz, CV_16S);
        abs8.create(sz, CV_8UC3);
        mask8.create(sz, CV_8UC3);
        inv8.create(sz, CV_8UC3);
        for (int i = 0; i < 3; ++i) {
            ch[i].create(sz, CV_8U);
            den[i].create(sz, CV_8U);
            half[i].create(sz / 2, CV_8U);
        }
        halfF.create(sz / 2, CV_32F);
        meanF.create(sz / 2, CV_32F);
        sqF.create(sz / 2, CV_32F);
        varF.create(sz / 2, CV_32F);
        aF.create(sz / 2, CV_32F);
        bF.create(sz / 2, CV_32F);
        aHalf8.create(sz / 2, CV_8U);
        bHalf8.create(sz / 2, CV_8U);
        aFull8.create(sz, CV_8U);
        bFull8.create(sz, CV_8U);
        m16.create(sz, CV_16S);
        q8.create(sz, CV_8U);
        curSmall.create(sz / 8, CV_8U);
        diffSmall.create(sz / 8, CV_8U);
        hasPrevSmall = false;
        motionEma = 0.0f;
        darkMask.create(sz, CV_8U);
    }

    void ensureBayer(const cv::Size &sz)
    {
        if (bayerSize == sz)
            return;
        bayerSize = sz;
        bayer.create(sz, CV_8U);
        // 4×4 拜耳矩阵阈值化成 0/1 抖动（打乱色带的等间距台阶）
        static const int bayer4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 },
                                          { 3, 11, 1, 9 },  { 15, 7, 13, 5 } };
        for (int y = 0; y < sz.height; ++y)
            for (int x = 0; x < sz.width; ++x)
                bayer.at<uchar>(y, x) = bayer4[y % 4][x % 4] >= 8 ? 1 : 0;
    }
};

// ---- ① 色彩：对比度 + 饱和度（cv 矩阵算子，SIMD 加速）+ 高光软肩 ----
// 数学与旧逐像素公式一致：out = A*c + B*gray + C（A=cont*sat/1e4，
// B=cont*(100-sat)/1e4，C=128*(100-cont)/100），强度 0 时为恒等。
// 高光软肩：对比度以 128 为轴放大，近白像素（课件白底 240+）会被推过 255 而
// saturate 成片死白（实测 85% 画面过曝）。改为 16S 中间结果 + 软肩压缩：
// 超 248 的部分按 5% 斜率收敛（265→249），白底保留"变亮一点"的对比感、不再死白。
void applyVivid(cv::Mat &bgr, int strength, FxWorkspace &ws)
{
    const int s = std::clamp(strength, 0, 100);
    const double contC = 100 + 25 * s / 100.0;
    const double satC = 100 + 50 * s / 100.0;
    const double A = contC * satC / 10000.0;
    const double B = contC * (100.0 - satC) / 10000.0;
    const double C = 128.0 * (100.0 - contC) / 100.0;

    // 灰度 = (B+G+R)/3，展开成三通道后一次仿射合成（16S 承载超 255 的虚拟值）
    cv::Mat grayM = (cv::Mat_<double>(1, 3) << 1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);
    cv::transform(bgr, ws.gray1, grayM);
    cv::cvtColor(ws.gray1, ws.gray3, cv::COLOR_GRAY2BGR);
    cv::addWeighted(bgr, A, ws.gray3, B, C, ws.tmp16, CV_16S);
    cv::split(ws.tmp16, ws.ch16);

    // 软肩：v' = v − 0.95×max(0, v−248)（248 以内恒等；以上快速收敛，8U 转换兜底）
    for (int i = 0; i < 3; ++i) {
        cv::subtract(ws.ch16[i], cv::Scalar(248), ws.exc16);
        cv::max(ws.exc16, 0, ws.exc16);
        cv::addWeighted(ws.ch16[i], 1.0, ws.exc16, -0.95, 0, ws.ch16[i], CV_16S);
    }
    cv::merge(ws.ch16, ws.tmp16);
    ws.tmp16.convertTo(bgr, CV_8U); // 饱和回 8U（极端值兜底）
}

// ---- ② 降噪：快速引导滤波（自引导，r/eps 控制平滑，强度混合保细节）----
// 单通道：统计（mean/var）在 1/2 采样图上以 float 计算，a/b 上采样后以 8U 整数
// 应用到全分辨率（q = (a8*I)/255 + b8）——float 全分辨率带宽是性能杀手，8U 近似
// 精度足够（结果还要与原图按强度混合）。
void guidedChannel(const cv::Mat &I8, cv::Mat &out8, FxWorkspace &ws, int idx, int r,
                   float eps)
{
    cv::resize(I8, ws.half[idx], cv::Size(), 0.5, 0.5, cv::INTER_AREA);
    ws.half[idx].convertTo(ws.halfF, CV_32F);

    const int rs = std::max(1, r / 2);
    cv::boxFilter(ws.halfF, ws.meanF, -1, cv::Size(2 * rs + 1, 2 * rs + 1));
    cv::multiply(ws.halfF, ws.halfF, ws.sqF);
    cv::boxFilter(ws.sqF, ws.varF, -1, cv::Size(2 * rs + 1, 2 * rs + 1));
    cv::subtract(ws.varF, ws.meanF.mul(ws.meanF), ws.varF); // var = E[I²] - E[I]²

    ws.aF = ws.varF / (ws.varF + eps);        // a ∈ [0,1]
    ws.bF = ws.meanF.mul(1.0f - ws.aF);       // b = mean*(1-a) ∈ [0,255]

    ws.aF.convertTo(ws.aHalf8, CV_8U, 255.0); // a8 = a*255
    ws.bF.convertTo(ws.bHalf8, CV_8U);        // b8 = round(b)
    cv::resize(ws.aHalf8, ws.aFull8, I8.size(), 0, 0, cv::INTER_LINEAR);
    cv::resize(ws.bHalf8, ws.bFull8, I8.size(), 0, 0, cv::INTER_LINEAR);

    // q = (a8*I + 128)/255 + b8（8U 整数近似，舍入补偿 128）。
    // 乘积必须用 32S 承载：a8*I8 最大 255×255=65025 超出 int16 上限，16S 会环绕成负数、
    // 经 convertScaleAbs 取绝对值后强边缘亮侧被翻成近黑（白底课件文字边缘出暗斑）
    cv::multiply(ws.aFull8, I8, ws.m16, 1.0, CV_32S);
    cv::convertScaleAbs(ws.m16, ws.q8, 1.0 / 255.0, 0.5);
    cv::add(ws.q8, ws.bFull8, out8, cv::noArray(), CV_8U);
}

void applyDenoise(cv::Mat &bgr, int strength, float motion, FxWorkspace &ws)
{
    // 运动自适应：运动越大降噪越轻（0.45 系数）——引导滤波会把运动区的压缩涂抹
    // 抹开、与锐化勾边叠加成"拖影幻影"（板书+人像场景的主诉）；静止区全量降噪。
    const int s = std::clamp(
        static_cast<int>(std::lround(strength * (1.0 - 0.45 * std::clamp(motion, 0.0f, 1.0f)))),
        0, 100);
    if (s <= 0)
        return; // 运动满档：本帧跳过降噪（运动区保持原样，比抹糊更不显幻影）
    // 引导滤波参数：小半径+低 eps——大半径/大 eps 会把平坦背景抹成"塑料"并在人物
    // 边缘产生光环（halo），人物与背景观感脱节（实测教训）；强度主要靠混合系数体现
    const int r = std::max(3, std::max(bgr.cols, bgr.rows) / 400);
    const float eps = (6.0f + 18.0f * s / 100.0f) * (6.0f + 18.0f * s / 100.0f);

    // 快速引导滤波逐通道处理（q = a*I + b）
    cv::split(bgr, ws.ch);
    for (int i = 0; i < 3; ++i)
        guidedChannel(ws.ch[i], ws.den[i], ws, i, r, eps);
    cv::merge(ws.den, 3, ws.tmp3);

    // 强度 = 原图与降噪结果的混合系数：0.20~0.80（保留更多原始质感）
    const double alpha = 0.20 + 0.60 * s / 100.0;
    cv::addWeighted(ws.tmp3, alpha, bgr, 1.0 - alpha, 0, bgr);
}

// ---- ③ 亮度：CLAHE(L 通道) + 暗部优先提亮曲线 + 暗部去色带 ----
void applyTone(cv::Mat &bgr, int strength, FxWorkspace &ws)
{
    const int s = std::clamp(strength, 0, 100);
    // CLAHE：clipLimit 随强度加大（对比度拉得更狠），上限 5 防光晕
    cv::Ptr<cv::CLAHE> clahe = cv::createCLAHE(1.0 + 4.0 * s / 100.0, cv::Size(8, 8));
    cv::Mat lab;
    cv::cvtColor(bgr, lab, cv::COLOR_BGR2Lab);
    std::vector<cv::Mat> ch;
    cv::split(lab, ch);
    clahe->apply(ch[0], ch[0]);

    // 去色带：提亮暗部后台阶更明显；暗区(L<100)叠加 4×4 拜耳 ±1 抖动
    ws.ensureBayer(ch[0].size());
    cv::threshold(ch[0], ws.darkMask, 100, 255, cv::THRESH_BINARY_INV);
    cv::add(ch[0], ws.bayer, ch[0], ws.darkMask);

    cv::merge(ch, lab);
    cv::cvtColor(lab, bgr, cv::COLOR_Lab2BGR);

    // 暗部优先提亮（shadow-weighted lift）替代旧的全局 Gamma：
    //   out = i + maxLift·w(i)，w 在 L≤60 满权重、平滑衰减到 L≈180 归零。
    //   白底/高光（PPT、L>200）完全不动——课件录屏提亮讲师暗窗不再把白底一起抬
    //   （全局 Gamma 是"提亮伤白底/白底被过曝守卫反复压"这一循环的根源）。
    const double maxLift = 45.0 * s / 100.0;
    cv::Mat lut(1, 256, CV_8U);
    for (int i = 0; i < 256; ++i) {
        double w = (180.0 - i) / 120.0; // L=60 → 1.0，L=180 → 0
        w = std::clamp(w, 0.0, 1.0);
        w = w * w * (3.0 - 2.0 * w); // smoothstep 平滑过渡，防台阶
        lut.at<uchar>(i) = cv::saturate_cast<uchar>(i + maxLift * w);
    }
    cv::LUT(bgr, lut, bgr);
}

// ---- 运动估计：1/8 小图帧差 → 变化像素占比 → EMA 平滑 [0,1] ----
// 旧口径是全帧均值差：小窗讲师只占画面一小块，人怎么动均值几乎不变，
// 运动自适应形同虚设——板书/PPT+人像场景的"强幻影"（降噪抹开运动区压缩涂抹、
// 锐化再勾边）由此而来。改为变化像素占比：20% 像素变化 → 满档运动，
// 小窗动作也能被感知，供降噪/锐化做运动自适应（运动区轻处理、静止区全量处理）。
float updateMotion(cv::Mat &cur, FxWorkspace &ws)
{
    // 全帧转灰度后缩到 1/8 小图再帧差（单通道，countNonZero 才可用；
    // 也比旧"全尺寸三通道 absdiff"省一个量级的带宽）
    cv::Mat gray;
    cv::cvtColor(cur, gray, cv::COLOR_BGR2GRAY);
    cv::resize(gray, gray, ws.curSmall.size(), 0, 0, cv::INTER_AREA);
    if (!ws.hasPrevSmall) {
        gray.copyTo(ws.curSmall);
        ws.hasPrevSmall = true;
        ws.motionEma = 0.0f;
        return 0.0f;
    }
    cv::absdiff(gray, ws.curSmall, ws.diffSmall);
    const double changed = static_cast<double>(cv::countNonZero(ws.diffSmall > 12));
    gray.copyTo(ws.curSmall);
    const double total = static_cast<double>(ws.diffSmall.total());
    const float m = static_cast<float>(std::min(1.0, changed / total * 5.0));
    ws.motionEma = 0.7f * ws.motionEma + 0.3f * m; // EMA 平滑防参数跳动
    return ws.motionEma;
}

// ---- ④ 锐化：unsharp mask（SIMD 算子）+ 运动自适应幅度 ----
void applySharpen(cv::Mat &bgr, int strength, float motion, FxWorkspace &ws)
{
    const double amount = (0.2 + 0.6 * std::clamp(strength, 0, 100) / 100.0)
                          * (1.0 - 0.5 * motion); // 运动调制加深（0.5）：运动区轻锐化，
                                                  // 防压缩涂抹被勾边成"幻影"（与降噪调制配套）
    cv::GaussianBlur(bgr, ws.blur8, cv::Size(0, 0), 1.0);

    // dtype=CV_16S 让 subtract/add 内部就地转换，省两次全帧 convertTo
    cv::subtract(bgr, ws.blur8, ws.diff16, cv::noArray(), CV_16S); // 高频差值

    // 差值阈值：|diff|≤3 视为噪声不锐化（掩码置零）
    cv::convertScaleAbs(ws.diff16, ws.abs8);
    cv::threshold(ws.abs8, ws.mask8, 3, 255, cv::THRESH_BINARY);
    cv::bitwise_not(ws.mask8, ws.inv8);
    ws.diff16.setTo(0, ws.inv8);

    cv::multiply(ws.diff16, cv::Scalar::all(amount), ws.prod16, 1, CV_16S);
    cv::add(bgr, ws.prod16, ws.out16, cv::noArray(), CV_16S);
    ws.out16.convertTo(bgr, CV_8U); // 饱和回 8U
}

} // namespace

namespace VideoFx {

void setWorkResolution(int longSide)
{
    s_workDim.store(longSide > 0 ? longSide : kDefaultWorkDim);
}

QImage apply(const QImage &src, const Options &opt)
{
    if (src.isNull() || !opt.anyOn())
        return src;

    // OpenCV 内部并行压到 ≤4 线程：避免与解码/GUI 线程抢核（首次调用设置一次）
    static const int threadsOnce = [] {
        cv::setNumThreads(qBound(1, QThread::idealThreadCount() / 2, 4));
        return 0;
    }();
    Q_UNUSED(threadsOnce);

    static thread_local FxWorkspace ws;

    // 长边超工作上限先降采样（负载自适应档位：正常 1920，丢帧时 1280）
    QImage img = src;
    const int workDim = s_workDim.load();
    if (qMax(img.width(), img.height()) > workDim)
        img = img.scaled(workDim, workDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    img = toBgr888(img);

    cv::Mat mat(img.height(), img.width(), CV_8UC3, img.bits(), img.bytesPerLine());
    ws.ensure(mat.size());

    // 运动水平（输入帧 1/8 小图帧差）：降噪/锐化做运动自适应（运动区轻处理防拖影幻影）
    const float motion = (opt.sharpen.on || opt.denoise.on) ? updateMotion(mat, ws) : 0.0f;

    if (opt.vivid.on && opt.vivid.strength > 0)
        applyVivid(mat, opt.vivid.strength, ws);
    if (opt.denoise.on && opt.denoise.strength > 0)
        applyDenoise(mat, opt.denoise.strength, motion, ws);
    if (opt.tone.on && opt.tone.strength > 0)
        applyTone(mat, opt.tone.strength, ws);
    if (opt.sharpen.on && opt.sharpen.strength > 0)
        applySharpen(mat, opt.sharpen.strength, motion, ws);

    return img;
}

// 参数 → FFmpeg 滤镜串（导出联动）。注意：这是**近似**映射，与播放端实现存在已知差异——
//   vivid → eq=contrast/saturation：无播放端的软肩压缩。软肩无法用后级滤镜恢复（eq 内部
//           已对超界值先行截断，曲线滤镜看不到原始超界量），白底在导出端可能到 255 死白；
//           且 eq 的 saturation 是 YUV 色度缩放、并非均值灰 lerp 的同式；
//   denoise → hqdn3d：**时域参数恒为 0**（播放端引导滤波是纯空域，时域会在运动区拖影；
//           2026-10-15 对齐），空域强度近似；无播放端的运动自适应与 alpha 混合，全量应用；
//   tone → eq=gamma：暗部 lift 的近似（按 L=60 处提亮量反解 γ≈1−0.45s），CLAHE 无精确对应，不映射；
//   sharpen → unsharp=7:7:amount：核尺寸与播放端 7×7 一致（2026-10-15 起，原 5×5 频带
//           偏宽）；色度两侧都不锐化（unsharp chroma_amount 默认 0）；无播放端的 |diff|≤3 噪声门。
QString toFfmpegChain(const Options &opt)
{
    const auto num = [](double v) { return QString::number(v, 'f', 2); };
    QStringList parts;
    if (opt.vivid.on && opt.vivid.strength > 0) {
        const double s = std::clamp(opt.vivid.strength, 0, 100) / 100.0;
        parts << QStringLiteral("eq=contrast=%1:saturation=%2")
                     .arg(num((100.0 + 25.0 * s) / 100.0), num((100.0 + 50.0 * s) / 100.0));
    }
    if (opt.denoise.on && opt.denoise.strength > 0) {
        const double s = std::clamp(opt.denoise.strength, 0, 100) / 100.0;
        // 第 3/4 位是亮度/色度时域强度：恒 0，与播放端纯空域降噪保持一致（运动区不拖影）
        parts << QStringLiteral("hqdn3d=%1:%2:0:0")
                     .arg(num(1.0 + 3.0 * s), num(1.0 + 2.0 * s));
    }
    if (opt.tone.on && opt.tone.strength > 0) {
        // 暗部 lift 的近似等价（eq 无逐区间曲线）：按 L=60 处的提亮量反解等效 gamma
        // （lift 22.5/255 ≈ γ0.70，45/255 ≈ γ0.55 → γ ≈ 1 − 0.45×s）
        const double s = std::clamp(opt.tone.strength, 0, 100) / 100.0;
        parts << QStringLiteral("eq=gamma=%1").arg(num(1.0 - 0.45 * s));
    }
    if (opt.sharpen.on && opt.sharpen.strength > 0) {
        const double s = std::clamp(opt.sharpen.strength, 0, 100) / 100.0;
        parts << QStringLiteral("unsharp=7:7:%1").arg(num(0.2 + 0.6 * s));
    }
    return parts.join(QLatin1Char(','));
}

} // namespace VideoFx
