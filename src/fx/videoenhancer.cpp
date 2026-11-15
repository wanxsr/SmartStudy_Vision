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
//   ② denoise **时域降噪**（2026-10-18：静止画面多帧指数平均去压缩噪斑，逐帧均差
//             门控——切镜/运动当场跟随不拖影）+ 快速引导滤波（自引导，三通道一体：
//             统计在 1/2 采样图上计算，a/b 上采样后全分辨率应用——"fast guided filter"
//             经典做法）：时间轴 + 空域双边保持两级去噪。**运动自适应**：运动越大降噪越轻，
//             防运动区压缩涂抹被抹成拖影幻影（板书+人像场景）。
//   ③ tone    亮度：CLAHE 只作用于 LAB 的 L 通道；暗部优先提亮曲线（shadow-weighted
//             lift：L≤60 满权重平滑衰减到 L≈180 归零，白底/高光不动）；暗部(L<100)加
//             4×4 拜耳抖动去色带（仅 tone 开启时）。
//   ④ sharpen CAS（Contrast Adaptive Sharpening，AMD 开源；2026-10-18 由 unsharp 换入，
//             高对比边缘自动少勾边防光晕、近白区防过冲，且免高斯模糊更省时）。
//             运动自适应：运动越大锐化幅度越低；|差|≤3 噪声门保留。
// 强度 0~100 由设置页/画质 Agent 给定；调用方（VideoFxWorker）已保证 latest-wins。
// 中间缓冲全部经 thread_local 工作区复用（单工作线程），避免每帧反复分配。

namespace {

// 默认滤镜工作长边上限（4K 源压到该尺寸处理）；可被负载自适应调低
constexpr int kDefaultWorkDim = 1920;
std::atomic<int> s_workDim { kDefaultWorkDim };
// 负载降级阶梯（0~4，语义见 videoenhancer.h）：worker 按丢帧驱动，离线管线恒 0
std::atomic<int> s_degrade { 0 };
// 离线管线标记（画质审计 Bug2，2026-11-16）：置真期间 apply 强制 L0——离线副本
// 不随播放负载降级（此前 s_degrade 进程级共享，播放丢帧会静默劣化生成中的副本）
std::atomic<bool> s_offlinePipeline { false };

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
    // 时域降噪（2026-10-18 进播放链：静止画面多帧平均，运动/切镜当场跟随）
    cv::Mat temporalSmooth;
    bool temporalHas = false;
    // CAS 锐化的邻域源副本（in/out 分离：并行下原位读写邻行是数据竞争，R7 修复）
    cv::Mat casSrc;
    // 降噪（快速引导滤波：三通道一体，统计在 1/2 图、a/b 上采样后全分辨率应用）
    cv::Mat half3, halfF3, meanF3, sqF3, varF3, aF3, bF3, a8Half, b8Half, aUp, bUp;
    // 运动估计
    cv::Mat curSmall, diffSmall;
    bool hasPrevSmall = false;
    float motionEma = 0.0f;
    double smallDiffMean = 255.0; // 1/8 小图帧差均值（时域降噪的切镜/运动门控用）
    // 时域降噪的像素级运动掩码（1/8 块判运动，上采样回全分辨率选择输出）
    cv::Mat smoothSmall, maskSmall, maskFull, tmpOut;
    // 连续低运动帧数（空域降噪收缩用：静止确认后空域让位给时域平均）
    int stillFrames = 0;
    // 亮度去色带
    cv::Mat bayer;
    cv::Size bayerSize;

    void ensure(const cv::Size &sz)
    {
        if (size == sz)
            return;
        size = sz;
        temporalSmooth.create(sz, CV_8UC3);
        temporalHas = false;
        casSrc.create(sz, CV_8UC3);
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
        stillFrames = 0;
        smoothSmall.create(sz / 8, CV_8U);
        maskSmall.create(sz / 8, CV_8U);
        maskFull.create(sz, CV_8U);
        tmpOut.create(sz, CV_8UC3);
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

    // ---- 时域降噪（像素级运动门控版，2026-11-06 治"人物幻影"）----
    // 静止画面多帧指数平均把压缩噪斑/颗粒在时间轴上抵消。旧版按 1/8 均差的全局
    // gate 缩 β——小窗讲师/人物只占画面几个百分点，动得再明显全帧均值也几乎不变，
    // 门控判定"基本静止"→ 时域把人拖在旧位置叠出双重影像（用户实测的"人物幻影"
    // 主诉），空域引导滤波再抹开、CAS 再勾边，幻影更明显。
    // 像素级门控：每个 1/8 块拿"当前帧 vs 时域缓冲"做差，差大的块（人物/运动区）
    // 直接用当前帧（不沾混合），差小的块（静止背景）用混合结果继续积累降噪。
    // 噪声 ±6 在 1/8 块均值下 ≈±2，远低于门限 12——静止区的降噪能力不受影响；
    // 人物块差值 = 位移×内容差，轻松过门限。缓冲区照旧全帧推进（tmpOut 就是缓冲
    // 新值），运动残留按指数衰减、缓冲不会卡死在旧画面。
    // β=0.45×强度：残差 (1-β)^n 快速收敛；切镜=全帧差值过门限=整帧跟随，天然归零。
    {
        constexpr double kMoveDiff = 12.0; // 1/8 块均值灰度差 ≥ 此值判运动块
        const double beta = 0.45 * (s / 100.0);
        if (!ws.temporalHas) {
            bgr.copyTo(ws.temporalSmooth); // 首帧：只建参照，无时域混合（空域照常做）
            ws.temporalHas = true;
        } else {
            // ① 运动掩码（用推进前的旧缓冲做差：人物新位置对旧缓冲差值最大，掩得最准）
            cv::resize(ws.temporalSmooth, ws.smoothSmall, ws.curSmall.size(), 0, 0, cv::INTER_AREA);
            cv::cvtColor(ws.smoothSmall, ws.smoothSmall, cv::COLOR_BGR2GRAY);
            cv::absdiff(ws.curSmall, ws.smoothSmall, ws.diffSmall);
            cv::threshold(ws.diffSmall, ws.maskSmall, kMoveDiff, 255, cv::THRESH_BINARY);
            cv::resize(ws.maskSmall, ws.maskFull, bgr.size(), 0, 0, cv::INTER_LINEAR);
            // ② 混合一次：结果既是输出候选也是缓冲新值（缓冲照旧全帧推进）
            cv::addWeighted(ws.temporalSmooth, beta, bgr, 1.0 - beta, 0, ws.tmpOut);
            ws.tmpOut.copyTo(ws.temporalSmooth);
            // ③ 输出端按掩码选择：静止块写混合结果，运动块保持当前帧（8px 双线性羽化，
            //    掩码边界自然过渡；"非零即拷"对运动侧略保守——宁要轻微欠降噪不要幻影）
            cv::bitwise_not(ws.maskFull, ws.maskFull);
            ws.tmpOut.copyTo(bgr, ws.maskFull);
        }
    }
    // 引导滤波参数：小半径+低 eps——大半径/大 eps 会把平坦背景抹成"塑料"并在人物
    // 边缘产生光环（halo），人物与背景观感脱节（实测教训）；强度主要靠混合系数体现
    const int r = std::max(3, std::max(bgr.cols, bgr.rows) / 400);
    const float eps = (6.0f + 18.0f * s / 100.0f) * (6.0f + 18.0f * s / 100.0f);

    // ---- 空域/时域分工（2026-11-06，治"静态课件被抹软"）----
    // 确认静止（连续低运动 ≥45 帧≈1.5s）后，空域引导滤波平滑收缩到 35%——
    // 静止画面时域多帧平均是"真信号平均"（噪斑在时间轴抵消、纹理保留），
    // 空域平滑才是"塑料感/抹软"的来源。前 45 帧保持全量空域（单帧降噪断言与
    // 视觉兜底），静止越久收缩越深（45→90 帧平滑过渡，防参数跳变）。运动一来
    // 立即恢复全量空域（时域门控本来就会跟随原帧）。
    if (motion < 0.05f)
        ws.stillFrames = std::min(ws.stillFrames + 1, 4000);
    else
        ws.stillFrames = 0;
    double spatialScale = 1.0;
    if (ws.stillFrames >= 45) {
        const double t = std::min(1.0, double(ws.stillFrames - 45) / 45.0);
        spatialScale = 1.0 - 0.65 * (t * t * (3.0 - 2.0 * t)); // 1.0 → 0.35 smoothstep
    }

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
    const double alpha = (0.20 + 0.60 * s / 100.0) * spatialScale; // 0.20~0.80 × 静止收缩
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
// useClahe=false（课件模式）：跳过 CLAHE——平坦白底上 CLAHE 放大压缩块产生"脏感"，
// 只保留抖动与暗部 lift；CLAHE 仍留给发雾/背光路径（那里它是主药）。
void applyTone(cv::Mat &bgr, int strength, FxWorkspace &ws, bool useClahe)
{
    const int s = std::clamp(strength, 0, 100);
    // CLAHE：clipLimit 随强度加大（对比度拉得更狠），上限 5 防光晕。
    // （2026-10-17 试过"1/2 分辨率算增量场再上采样"——实测 CLAHE 全分辨率本就 ~2ms，
    // 增量场的 4 次缩放/叠加是净亏（12.3 vs 11.3ms），回退全分辨率，保留融合抖动循环。）
    if (useClahe) {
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
    }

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
        ws.smallDiffMean = 255.0; // 首帧无参照：时域门控视为全运动（走初始化路径）
        return 0.0f;
    }
    cv::absdiff(gray, ws.curSmall, ws.diffSmall);
    const double changed = static_cast<double>(cv::countNonZero(ws.diffSmall > 12));
    // 小图均差顺手算出（1/8 分辨率几乎免费）：供时域降噪做切镜/运动门控——
    // 语义近似"|当前帧 − 平滑帧|"（对噪声量级与突变灵敏度两者一致），省掉
    // 时域里单独的全帧 absdiff+mean 两趟（2026-10-18 R1 性能项）
    ws.smallDiffMean = cv::mean(ws.diffSmall)[0];
    gray.copyTo(ws.curSmall);
    const double total = static_cast<double>(ws.diffSmall.total());
    const float m = static_cast<float>(std::min(1.0, changed / total * 5.0));
    ws.motionEma = 0.7f * ws.motionEma + 0.3f * m; // EMA 平滑防参数跳动
    return ws.motionEma;
}

// ---- ④ 锐化：CAS（Contrast Adaptive Sharpening，AMD 开源算法）+ 运动自适应幅度 ----
// 2026-10-18 由 unsharp mask 换成 CAS（第一梯队②，核心公式照搬 ffmpeg vf_cas 参考实现）：
//   · 按局部 min/max 算自适应幅度 amp——高对比边缘少勾边（防光晕），近白区自动收敛
//     （mn+mn2 与 511-mx-mx 取 min，白底不被推过冲），中低对比边缘锐化最足；
//   · 单遍 3×3 邻域循环，不需要先做高斯模糊（省掉旧路径最贵的一步 ~5ms）；
//   · 强度标定**有意偏离 ffmpeg**：ffmpeg 滑杆拉满时权重→1/4.01，平坦区偏差增益 1/(1+4w)
//     趋于发散（实测压缩噪声源 ×3+ 放大）——本实现把 |w| 上限压到 0.125（增益封顶 2.0），
//     保留边缘自适应特性的同时与旧 unsharp 的噪声放大水平相当；
//   · 保留旧 |差|≤3 噪声门（平坦区噪声不锐化）与运动调制（运动区轻锐化防幻影）。
void applySharpen(cv::Mat &bgr, int strength, float motion, FxWorkspace &ws)
{
    const int s = std::clamp(strength, 0, 100);
    const float wMax = 0.02f + 0.105f * (s / 100.0f); // |w| ∈ [0.02, 0.125] → 增益 ≤ 2.0
    const float motionK = 1.0f - 0.5f * std::clamp(motion, 0.0f, 1.0f);

    // 邻域一律从副本读（R7 审查修复）：原位读写在 parallel_for 下有跨行数据竞争
    // （A 线程读 y-1 行时 B 线程正在写它），且右邻/左邻会读到本帧已锐化值造成方向偏移。
    // ffmpeg 原版也是 in/out 分离。副本 + 逐像素写回，代价一次 6MB 拷贝（~1.5ms）。
    bgr.copyTo(ws.casSrc);

    const int cols = bgr.cols;
    cv::parallel_for_(cv::Range(1, bgr.rows - 1), [&](const cv::Range &range) {
        for (int y = range.start; y < range.end; ++y) {
            const uchar *pu = ws.casSrc.ptr<uchar>(y - 1);
            uchar *pc = bgr.ptr<uchar>(y);
            const uchar *pm = ws.casSrc.ptr<uchar>(y);
            const uchar *pd = ws.casSrc.ptr<uchar>(y + 1);
            // 逐像素（x 步进 3）：噪声门只在 G 通道评一次（平坦区省 2/3 门评估），
            // 通过后 B/G/R 三通道一起做 CAS。BGR 交错：左右同通道 = ±3 字节。
            for (int x = 3; x < cols - 3; ++x) {
                const int g = x * 3 + 1;
                // 噪声门（比 unsharp 时代更严——CAS 的四邻差比高斯差对噪声更敏感）：
                // ① |e-四邻均值|>5（|4e-Σ|>20）；② 四邻自身有真实起伏（max-min≥10）。
                // 孤立噪声点两条件很难同时满足（R1 实测：只留①时平坦噪声 ×1.8），边缘轻松通过。
                const int gb = pu[g], gd = pm[g - 3], ge = pm[g], gf = pm[g + 3], gh = pd[g];
                const int diff = ge * 4 - (gb + gd + gf + gh);
                const int spread = std::max(std::max(gb, gd), std::max(gf, gh))
                                   - std::min(std::min(gb, gd), std::min(gf, gh));
                if ((diff <= 20 && diff >= -20) || spread < 10)
                    continue;
                for (int c = 0; c < 3; ++c) {
                    const int o = x * 3 + c;
                    const int b = pu[o], d = pm[o - 3], e = pm[o], f = pm[o + 3], h = pd[o];
                    const int a = pu[o - 3], cc = pu[o + 3], gg = pd[o - 3], i = pd[o + 3];
                    int mn = std::min(std::min(d, e), std::min(f, std::min(b, h)));
                    const int mn2 = std::min(std::min(mn, a), std::min(std::min(cc, gg), i));
                    int mx = std::max(std::max(d, e), std::max(f, std::max(b, h)));
                    const int mx2 = std::max(std::max(mx, a), std::max(std::max(cc, gg), i));
                    mn += mn2; // 两级 min/max 求和：软 min/max（ffmpeg 同款）
                    mx += mx2;
                    const float amp = std::sqrt(
                        std::clamp(std::min(float(mn), 511.0f - float(mx)) / float(mx), 0.0f, 1.0f));
                    const float w = -amp * wMax * motionK; // 负权重：中心相对四邻放大
                    pc[o] = cv::saturate_cast<uchar>(
                        (float(b + d + f + h) * w + float(e)) / (1.0f + 4.0f * w));
                }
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

void setDegradeLevel(int level)
{
    const int lvl = std::clamp(level, 0, 4);
    s_degrade.store(lvl);
    // L2 起工作档降到 1280，其余档回默认（工作分辨率随级联管理，调用方只管级）
    s_workDim.store(lvl >= 2 ? 1280 : kDefaultWorkDim);
}

void setOfflinePipeline(bool on)
{
    s_offlinePipeline.store(on);
}

int degradeLevel()
{
    return s_degrade.load(std::memory_order_relaxed);
}

QImage apply(const QImage &src, const Options &opt, int maxDim)
{
    if (src.isNull() || !opt.anyOn())
        return src;

    // ---- 负载降级阶梯（worker 驱动；离线管线强制 L0，见 s_offlinePipeline）----
    const int lvl = s_offlinePipeline.load(std::memory_order_relaxed)
                        ? 0
                        : s_degrade.load(std::memory_order_relaxed);
    if (lvl >= 4)
        return src; // L4 整链旁路：播放器的底线是"不卡"，其次才是"更好看"

    // OpenCV 内部并行压到 ≤6 线程：避免与解码/GUI 线程抢核（首次调用设置一次）。
    // 2026-10-17 由 4 提到 6（24 核机上实测并行段再省 ~15%，GUI/解码仍有充足余量）
    static const int threadsOnce = [] {
        cv::setNumThreads(qBound(1, QThread::idealThreadCount() / 2, 6));
        return 0;
    }();
    Q_UNUSED(threadsOnce);

    static thread_local FxWorkspace ws;

    // 长边超工作上限先降采样（负载自适应档位：正常 1920，L2 起降到 1280）；
    // 离线管线传 maxDim=0 走全分辨率（没有实时预算）
    QImage img = src;
    int workDim = maxDim >= 0 ? maxDim : s_workDim.load();
    if (lvl >= 2 && workDim > 1280)
        workDim = 1280;
    if (workDim > 0 && qMax(img.width(), img.height()) > workDim)
        img = img.scaled(workDim, workDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    img = toBgr888(img);

    cv::Mat mat(img.height(), img.width(), CV_8UC3, img.bits(), img.bytesPerLine());
    ws.ensure(mat.size());

    // 运动水平（输入帧 1/8 小图帧差）：降噪/锐化做运动自适应（运动区轻处理防拖影幻影）。
    // 只在实际要跑降噪/锐化时才更新（L1/L3 砍段后不白付一次小图分析）
    const bool doDenoise = opt.denoise.on && lvl < 1;
    const bool doSharpen = opt.sharpen.on && lvl < 3;
    const float motion = (doSharpen || doDenoise) ? updateMotion(mat, ws) : 0.0f;

    if (opt.vivid.on && opt.vivid.strength > 0)
        applyVivid(mat, opt.vivid.strength);
    if (doDenoise && opt.denoise.strength > 0)
        applyDenoise(mat, opt.denoise.strength, motion, ws);
    if (opt.tone.on && opt.tone.strength > 0)
        applyTone(mat, opt.tone.strength, ws, !opt.skipClahe);
    if (doSharpen && opt.sharpen.strength > 0)
        applySharpen(mat, opt.sharpen.strength, motion, ws);

    return img;
}

// 参数 → FFmpeg 滤镜串（导出联动）。注意：这是**近似**映射，与播放端实现存在已知差异——
//   vivid → eq=contrast/saturation：无播放端的软肩压缩。软肩无法用后级滤镜恢复（eq 内部
//           已对超界值先行截断，曲线滤镜看不到原始超界量），白底在导出端可能到 255 死白；
//           且 eq 的 saturation 是 YUV 色度缩放、并非均值灰 lerp 的同式；
//   denoise → hqdn3d：空域强度近似（播放端另有时域 IIR 降噪——此串只用于兼容回退/展示，
//           真链导出/副本走 OpenCV 原链不受此近似影响）；无运动自适应与 alpha 混合，全量应用；
//   tone → eq=gamma：暗部 lift 的近似（按 L=60 处提亮量反解 γ≈1−0.45s），CLAHE 无精确对应，不映射；
//   sharpen → cas：播放端同款 CAS 算法（ffmpeg cas 滤镜，滑杆 0~1 与内部 -16→-4.01 映射一致）；
//           无播放端的 |diff|≤3 噪声门与运动调制。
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
        // 与播放端 CAS 同源：ffmpeg cas 的 strength 0~1 内部映射 -16→-4.01（同款公式）
        parts << QStringLiteral("cas=%1").arg(num(s));
    }
    return parts.join(QLatin1Char(','));
}

} // namespace VideoFx
