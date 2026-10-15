// ===== 画质增强自测（离线，链真实 videoenhancer.cpp + OpenCV）=====
// 断言四段的真实效果：降噪后方差下降、亮度段暗部提升、锐化后边缘梯度上升、
// 全关时输出≈原图（透传）、彩色段饱和度上升。
// 用法见 tools/enhance_selftest.sh
#include "videoenhancer.h"

#include <QElapsedTimer>
#include <QImage>

#include <cstdio>
#include <cstdlib>

static int g_fail = 0;

static void check(const char *name, bool cond, double detail = 0)
{
    std::printf("[%s] %s  (%.2f)\n", cond ? "PASS" : "FAIL", name, detail);
    if (!cond)
        ++g_fail;
}

// 均值/方差/平均梯度（边缘强度）的简易统计
static double meanLum(const QImage &img)
{
    const QImage m = img.convertToFormat(QImage::Format_Grayscale8);
    double sum = 0;
    for (int y = 0; y < m.height(); ++y) {
        const uchar *l = m.constScanLine(y);
        for (int x = 0; x < m.width(); ++x)
            sum += l[x];
    }
    return sum / (m.width() * m.height());
}

static double gradLum(const QImage &img)
{
    const QImage m = img.convertToFormat(QImage::Format_Grayscale8);
    double sum = 0;
    long n = 0;
    for (int y = 1; y < m.height() - 1; ++y) {
        const uchar *l = m.constScanLine(y);
        for (int x = 1; x < m.width() - 1; ++x) {
            sum += std::abs(l[x + 1] - l[x - 1]) + std::abs(l[x + m.width()] - l[x - m.width()]);
            ++n;
        }
    }
    return n ? sum / n : 0;
}

// 高频噪声能量：|像素 - 3x3 均值| 的均值。噪声让它显著升高，
// 双边降噪把它压下去，而结构（渐变/棋盘）基本不受影响——比全局方差更能代表"噪声"。
static double highFreqNoise(const QImage &img)
{
    const QImage m = img.convertToFormat(QImage::Format_Grayscale8);
    double sum = 0;
    long n = 0;
    for (int y = 1; y < m.height() - 1; ++y) {
        const uchar *l = m.constScanLine(y);
        for (int x = 1; x < m.width() - 1; ++x) {
            const int avg = (l[x - 1] + l[x] + l[x + 1] + l[x - m.width()] + l[x]
                             + l[x + m.width()] + l[x + m.width() - 1] + l[x + m.width()]
                             + l[x + m.width() + 1])
                            / 9;
            sum += std::abs(int(l[x]) - avg);
            ++n;
        }
    }
    return n ? sum / n : 0;
}

static double saturationOf(const QImage &img)
{
    double sum = 0;
    long n = 0;
    for (int y = 0; y < img.height(); y += 2) {
        const QRgb *l = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < img.width(); x += 2) {
            const QRgb p = l[x];
            const int mx = qMax(qRed(p), qMax(qGreen(p), qBlue(p)));
            const int mn = qMin(qRed(p), qMin(qGreen(p), qBlue(p)));
            sum += (mx - mn);
            ++n;
        }
    }
    return n ? sum / n : 0;
}

namespace {

int clampNoise(int v)
{
    return v + std::rand() % 24 - 12; // ±12 均匀噪声
}

// 合成测试图：暗部渐变 + 强噪声 + 清晰边缘（棋盘格区域）
QImage makeScene(int w, int h)
{
    QImage img(w, h, QImage::Format_BGR888);
    for (int y = 0; y < h; ++y) {
        uchar *l = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const int base = 40 + 60 * y / h;              // 40~100 渐变（偏暗）
            const int board = ((x / 16) + (y / 16)) % 2 ? 90 : 10; // 锐利棋盘边缘
            const int v = (x < w / 2) ? base : (base + board) / 2;
            const int n = clampNoise(v);
            l[x * 3 + 0] = uchar(qBound(0, n, 255));
            l[x * 3 + 1] = uchar(qBound(0, n, 255));
            l[x * 3 + 2] = uchar(qBound(0, n, 255));
        }
    }
    return img;
}

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const QImage scene = makeScene(640, 360);

    // 全关：透传
    {
        VideoFx::Options opt; // 全 off
        const QImage out = VideoFx::apply(scene, opt);
        check("全关：输出=原图", out == scene);
    }

    // 降噪：高频噪声能量应明显下降
    {
        VideoFx::Options opt;
        opt.denoise.on = true;
        opt.denoise.strength = 80;
        const QImage out = VideoFx::apply(scene, opt);
        check("降噪：高频噪声下降", highFreqNoise(out) < highFreqNoise(scene) * 0.6,
              highFreqNoise(out) / highFreqNoise(scene));
    }

    // 亮度：暗部整体提升
    {
        VideoFx::Options opt;
        opt.tone.on = true;
        opt.tone.strength = 80;
        const QImage out = VideoFx::apply(scene, opt);
        check("亮度：均值提升（暗部拉亮）", meanLum(out) > meanLum(scene) * 1.05,
              meanLum(out) / meanLum(scene));
    }

    // 锐化：边缘梯度上升
    {
        VideoFx::Options opt;
        opt.sharpen.on = true;
        opt.sharpen.strength = 80;
        const QImage out = VideoFx::apply(scene, opt);
        check("锐化：边缘梯度上升", gradLum(out) > gradLum(scene),
              gradLum(out) / gradLum(scene));
    }

    // 色彩：饱和度上升
    {
        // 先造一张彩色图（灰图饱和度无感）
        QImage color = scene;
        for (int y = 0; y < color.height(); ++y) {
            uchar *l = color.scanLine(y);
            for (int x = 0; x < color.width(); ++x) {
                l[x * 3 + 0] = uchar(40 + (x * 120 / color.width()));
                l[x * 3 + 1] = uchar(60);
                l[x * 3 + 2] = uchar(90);
            }
        }
        VideoFx::Options opt;
        opt.vivid.on = true;
        opt.vivid.strength = 80;
        const QImage out = VideoFx::apply(color, opt);
        check("色彩：饱和度上升", saturationOf(out) > saturationOf(color),
              saturationOf(out) / saturationOf(color));
    }

    // 引导滤波溢出回归（2026-10-13 修复：a·I 必须 32S 承载）：
    // 1920 宽白底"板书"条纹（真实工作分辨率的几何）——16S 时 a8×I8 超出 int16、
    // 邻边亮条被压暗 ~100 级（白底课件文字边缘暗斑的主场景 bug，16S 旧版实测 158）；
    // 修复后亮条应保持 253+。阈值 230 两版间隔充足。
    {
        const int W = 1920, H = 400;
        QImage img(W, H, QImage::Format_BGR888);
        for (int y = 0; y < H; ++y) {
            uchar *l = img.scanLine(y);
            for (int x = 0; x < W; ++x) {
                const int v = (x % 64 < 12) ? 0 : 255; // 12px 黑条 + 52px 白底
                l[x * 3 + 0] = l[x * 3 + 1] = l[x * 3 + 2] = uchar(v);
            }
        }
        VideoFx::Options opt;
        opt.denoise.on = true;
        opt.denoise.strength = 100;
        const QImage out = VideoFx::apply(img, opt);
        int minAdj = 255; // 黑条右侧 8px 亮条（边缘影响区内）的最暗值
        for (int y = 0; y < H; ++y) {
            const uchar *l = out.constScanLine(y);
            for (int bar = 0; bar * 64 + 12 < W; ++bar)
                for (int dx = 0; dx < 8; ++dx)
                    minAdj = qMin(minAdj, int(l[(bar * 64 + 12 + dx) * 3 + 1]));
        }
        check("降噪：白底强边缘亮侧无暗斑（16S 溢出回归）", minAdj > 230, minAdj);
    }

    // 实时性粗检：640x360 全开单帧耗时应 < 50ms（半分辨率降噪的设计目标）
    {
        VideoFx::Options opt;
        opt.vivid = {true, 50};
        opt.denoise = {true, 50};
        opt.tone = {true, 50};
        opt.sharpen = {true, 50};
        VideoFx::apply(scene, opt); // 预热
        QElapsedTimer t;
        t.start();
        const int N = 10;
        for (int i = 0; i < N; ++i)
            VideoFx::apply(scene, opt);
        const double ms = double(t.elapsed()) / N;
        check("实时性：640x360 全开 <50ms/帧", ms < 50, ms);
    }

    if (g_fail == 0)
        std::printf("\n全部用例通过\n");
    else
        std::printf("\n%d 个用例失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
