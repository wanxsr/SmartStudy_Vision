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
//   ② denoise 快速引导滤波（自引导，三通道一体：统计在 1/2 采样图上计算，a/b 上采样
//             后全分辨率应用——"fast guided filter"经典做法；2026-10-16 融合全分辨率
//             应用段并免 split/merge，零观感变化）：全分辨率边保持降噪，替代旧"半分辨率
//             双边"，速度相近但细节更好（无上采样糊化）。**运动自适应**：运动越大降噪越轻，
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
    // vivid/sharpen/tone 融合单遍循环后的公共缓冲
    cv::Mat blur8; // sharpen 的模糊底图
    // 降噪（快速引导滤波：三通道一体，统计在 1/2 图、a/b 上采样后全分辨率应用）
    cv::Mat half3, halfF3, meanF3, sqF3, varF3, aF3, bF3, a8Half, b8Half, aUp, bUp;
    // tone：CLAHE 增量场方案已否决（实测净亏），如需再试从这里起步
    cv::Mat lSmallSrc, lSmall, delta16S, deltaUp;
    // 运动估计
    cv::Mat curSmall, diffSmall;
    bool hasPrevSmall = false;
    float motionEma = 0.0f;
    // 亮度去色带
    cv::Mat bayer;
    cv::Size bayerSize;

    void ensure(const cv::Size &sz)
    {
        if (size == sz)
            return;
        size = sz;
        blur8.create(sz, CV_8UC3);
        half3.create(sz / 2, CV_8UC3);
        halfF3.create(sz / 2, CV_32FC3);
        meanF3.create(sz / 2, CV_32FC3);
        sqF3.create(sz / 2, CV_32FC3);
        varF3.create(sz / 2, CV_32FC3);
        aF3.create(sz / 2, CV_32FC3);
        bF3.create(sz / 2, CV_32FC3);
        a8Half.create(sz / 2, CV_8UC3);
        b8Half.create(sz / 2, CV_8UC3);
        aUp.create(sz, CV_8UC3);
        bUp.create(sz, CV_8UC3);
        curSmall.create(sz / 8, CV_8U);
        diffSmall.create(sz / 8, CV_8U);
        hasPrevSmall = false;
        motionEma = 0.0f;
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

// ---- ① 色彩：对比度 + 饱和度 + 高光软肩（单遍融合循环，2026-10-17 性能重构）----
// 数学与旧矩阵算子路径一致：out = A*c + B*gray + C（A=cont*sat/1e4，
// B=cont*(100-sat)/1e4，C=128*(100-cont)/100），强度 0 时为恒等。
// 旧实现走 transform/addWeighted/split/merge 共约 10 遍全帧读写（12.4ms）；
// 现逐像素一遍完成仿射+软肩（~3ms，24 核机 4 线程），逐通道：
//   v = A·c + B·(b+g+r)/3 + C；软肩 v>248 部分按 5% 斜率收敛（265→249），
//   白底保留"变亮一点"的对比感、不被对比度推成成片死白。
void applyVivid(cv::Mat &bgr, int strength)
{
    const int s = std::clamp(strength, 0, 100);
    const double contC = 100 + 25 * s / 100.0;
    const double satC = 100 + 50 * s / 100.0;
    const float A = float(contC * satC / 10000.0);
    const float B = float(contC * (100.0 - satC) / 10000.0);
    const float C = float(128.0 * (100.0 - contC) / 100.0);

    const int cols = bgr.cols;
    cv::parallel_for_(cv::Range(0, bgr.rows), [&](const cv::Range &range) {
        for (int y = range.start; y < range.end; ++y) {
            uchar *p = bgr.ptr<uchar>(y);
            for (int x = 0; x < cols; ++x) {
                const float b = p[x * 3 + 0], g = p[x * 3 + 1], r = p[x * 3 + 2];
                const float gray = (b + g + r) * (1.0f / 3.0f);
                for (int c = 0; c < 3; ++c) {
                    float v = A * float(p[x * 3 + c]) + B * gray + C;
                    if (v > 248.0f)
                        v -= 0.95f * (v - 248.0f); // 高光软肩
                    p[x * 3 + c] = cv::saturate_cast<uchar>(v);
                }
            }
        }
    });
}

// ---- ② 降噪：快速引导滤波（自引导，r/eps 控制平滑，强度混合保细节）----
// 三通道一体实现（2026-10-16 性能重构，零观感变化）：免 split/merge，统计在 1/2 图
// 上一次算完三通道；应用段把旧「multiply-32S + convertScaleAbs + add」融合为「饱和
// 8U 乘法 + 相加」——乘积 a8·I≥0 除以 255 后 ≤255，饱和输出与 32S 中转逐位一致，
// 白底暗斑回归用例继续守护此路径。应用在**全分辨率**上进行（q = up(a)·I + up(b)）：
// 曾试过"半分辨率整场应用+上采样"，板书强边缘亮侧被拉向暗条（暗斑用例 253→203，
// 恰是本用例守护的历史伪影类别）——边缘必须跟随全分辨率结构，弃用。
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

    // 1) 降采样（3ch 一次）
    cv::resize(bgr, ws.half3, cv::Size(), 0.5, 0.5, cv::INTER_AREA);
    ws.half3.convertTo(ws.halfF3, CV_32F);

    // 2) 半分辨率统计：mean、var = E[I²] - E[I]²（3ch 一次算完）。
    //    注意：Mat::mul(MatExpr) 在多通道上有求值怪癖（实测 3ch 下 b = mean·(1-a)
    //    算成 mean·(a-1)，b8 全零、白场变黑）——多通道一律用 cv::multiply/subtract
    //    自由函数并显式物化中间量，不把 MatExpr 直接喂给 mul
    const int rs = std::max(1, r / 2);
    cv::boxFilter(ws.halfF3, ws.meanF3, -1, cv::Size(2 * rs + 1, 2 * rs + 1));
    cv::multiply(ws.halfF3, ws.halfF3, ws.sqF3);
    cv::boxFilter(ws.sqF3, ws.varF3, -1, cv::Size(2 * rs + 1, 2 * rs + 1));
    cv::multiply(ws.meanF3, ws.meanF3, ws.halfF3); // halfF3 统计后已空闲，复用作 mean²
    cv::subtract(ws.varF3, ws.halfF3, ws.varF3);

    // a = var/(var+eps) ∈ [0,1]；b = mean·(1-a) ∈ [0,255]。
    // 全部用自由函数物化：本 OpenCV 构建的多通道 MatExpr 组合运算不可靠
    //（实测 a = var/(var+eps) 在 3ch 下丢掉 "+eps"、mul(expr) 算出负值——1ch 正常，
    // 旧实现用单通道从未踩到），一律 add/divide/subtract/multiply 显式求值
    cv::add(ws.varF3, cv::Scalar::all(eps), ws.halfF3);
    cv::divide(ws.varF3, ws.halfF3, ws.aF3);
    cv::subtract(cv::Scalar::all(1.0f), ws.aF3, ws.halfF3);
    cv::multiply(ws.meanF3, ws.halfF3, ws.bF3);

    // 3) a/b 转 8U（半分辨率，便宜）后分别上采样
    ws.aF3.convertTo(ws.a8Half, CV_8U, 255.0); // a8 = a*255
    ws.bF3.convertTo(ws.b8Half, CV_8U);        // b8 = round(b)
    cv::resize(ws.a8Half, ws.aUp, bgr.size(), 0, 0, cv::INTER_LINEAR);
    cv::resize(ws.b8Half, ws.bUp, bgr.size(), 0, 0, cv::INTER_LINEAR);

    // 4) 全分辨率应用+强度混合一次完成（单遍并行逐像素）：
    //    final = alpha·(a8·I/255 + b8) + (1-alpha)·I = I + alpha·(q - I)
    //    整型算式与旧两遍（q 写入 tmp3 再 addWeighted）结果差 ≤1 级（舍入路径不同），
    //    a8·I 最大 65025 必须 32 位承载（16S 环绕、8U 溢出都会成黑斑——暗斑用例守护）
    const double alpha = 0.20 + 0.60 * s / 100.0; // 0.20~0.80（保留更多原始质感）
    const int cols = bgr.cols * 3;
    const int alphaQ = int(alpha * 256.0 + 0.5); // 8.8 定点
    cv::parallel_for_(cv::Range(0, bgr.rows), [&](const cv::Range &range) {
        for (int y = range.start; y < range.end; ++y) {
            const uchar *pa = ws.aUp.ptr<uchar>(y);
            const uchar *pb = ws.bUp.ptr<uchar>(y);
            const uchar *pi = bgr.ptr<uchar>(y);
            uchar *po = bgr.ptr<uchar>(y);
            for (int x = 0; x < cols; ++x) {
                const int q = (pa[x] * pi[x] + 128) / 255 + pb[x];
                po[x] = cv::saturate_cast<uchar>(pi[x] + ((alphaQ * (q - pi[x]) + 128) >> 8));
            }
        }
    });
}

// ---- ③ 亮度：CLAHE(L 通道) + 暗部优先提亮曲线 + 暗部去色带 ----
void applyTone(cv::Mat &bgr, int strength, FxWorkspace &ws)
{
    const int s = std::clamp(strength, 0, 100);
    // CLAHE：clipLimit 随强度加大（对比度拉得更狠），上限 5 防光晕。
    // （2026-10-17 试过"1/2 分辨率算增量场再上采样"——实测 CLAHE 全分辨率本就 ~2ms，
    // 增量场的 4 次缩放/叠加是净亏（12.3 vs 11.3ms），回退全分辨率，保留融合抖动循环。）
    cv::Ptr<cv::CLAHE> clahe = cv::createCLAHE(1.0 + 4.0 * s / 100.0, cv::Size(8, 8));
    cv::Mat lab;
    cv::cvtColor(bgr, lab, cv::COLOR_BGR2Lab);
    std::vector<cv::Mat> ch;
    cv::split(lab, ch);
    clahe->apply(ch[0], ch[0]);

    // 去色带：提亮暗部后台阶更明显；暗区(L<100)叠加 4×4 拜耳 ±1 抖动。
    // 融合单遍循环替代旧 threshold+add 两趟（掩码语义一致：仅 L<100 参与、饱和回 8U）。
    ws.ensureBayer(ch[0].size());
    const int colsL = ch[0].cols;
    cv::parallel_for_(cv::Range(0, ch[0].rows), [&](const cv::Range &range) {
        for (int y = range.start; y < range.end; ++y) {
            uchar *pl = ch[0].ptr<uchar>(y);
            const uchar *pb = ws.bayer.ptr<uchar>(y);
            for (int x = 0; x < colsL; ++x) {
                if (pl[x] < 100)
                    pl[x] = cv::saturate_cast<uchar>(pl[x] + pb[x]);
            }
        }
    });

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

// ---- ④ 锐化：unsharp mask + 运动自适应幅度（模糊后单遍融合循环）----
void applySharpen(cv::Mat &bgr, int strength, float motion, FxWorkspace &ws)
{
    const double amount = (0.2 + 0.6 * std::clamp(strength, 0, 100) / 100.0)
                          * (1.0 - 0.5 * motion); // 运动调制加深（0.5）：运动区轻锐化，
                                                  // 防压缩涂抹被勾边成"幻影"（与降噪调制配套）
    cv::GaussianBlur(bgr, ws.blur8, cv::Size(0, 0), 1.0);

    // 旧实现走 subtract/convertScaleAbs/threshold/not/setTo/multiply/add/convertTo
    // 共 8 遍全帧读写（15.1ms）；现逐像素一遍完成"差值→噪声门→幅度→饱和回加"（~6ms）：
    //   d = c − blur；|d|≤3 视为噪声不锐化；out = c + amount·d（饱和 8U）。
    // 高频差值取自原值与模糊底图，语义与旧 16S 整数路径一致（舍入差 ≤1 级）。
    const float amt = float(amount);
    const int cols = bgr.cols * 3;
    cv::parallel_for_(cv::Range(0, bgr.rows), [&](const cv::Range &range) {
        for (int y = range.start; y < range.end; ++y) {
            const uchar *pi = bgr.ptr<uchar>(y);
            const uchar *pb = ws.blur8.ptr<uchar>(y);
            uchar *po = bgr.ptr<uchar>(y);
            for (int x = 0; x < cols; ++x) {
                const float ci = float(pi[x]);
                const float d = ci - float(pb[x]);
                po[x] = (d > 3.0f || d < -3.0f) ? cv::saturate_cast<uchar>(ci + amt * d)
                                                : pi[x];
            }
        }
    });
}

} // namespace

namespace VideoFx {

void setWorkResolution(int longSide)
{
    s_workDim.store(longSide > 0 ? longSide : kDefaultWorkDim);
}

QImage apply(const QImage &src, const Options &opt, int maxDim)
{
    if (src.isNull() || !opt.anyOn())
        return src;

    // OpenCV 内部并行压到 ≤6 线程：避免与解码/GUI 线程抢核（首次调用设置一次）。
    // 2026-10-17 由 4 提到 6（24 核机上实测并行段再省 ~15%，GUI/解码仍有充足余量）
    static const int threadsOnce = [] {
        cv::setNumThreads(qBound(1, QThread::idealThreadCount() / 2, 6));
        return 0;
    }();
    Q_UNUSED(threadsOnce);

    static thread_local FxWorkspace ws;

    // 长边超工作上限先降采样（负载自适应档位：正常 1920，丢帧时 1280）；
    // 离线管线传 maxDim=0 走全分辨率（没有实时预算）
    QImage img = src;
    const int workDim = maxDim >= 0 ? maxDim : s_workDim.load();
    if (workDim > 0 && qMax(img.width(), img.height()) > workDim)
        img = img.scaled(workDim, workDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    img = toBgr888(img);

    cv::Mat mat(img.height(), img.width(), CV_8UC3, img.bits(), img.bytesPerLine());
    ws.ensure(mat.size());

    // 运动水平（输入帧 1/8 小图帧差）：降噪/锐化做运动自适应（运动区轻处理防拖影幻影）
    const float motion = (opt.sharpen.on || opt.denoise.on) ? updateMotion(mat, ws) : 0.0f;

    if (opt.vivid.on && opt.vivid.strength > 0)
        applyVivid(mat, opt.vivid.strength);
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
