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

    // ===== 2026-10-18 第一梯队新增 =====

    // 时域降噪：静止画面多帧平均进一步压噪（同底不同噪声实现的三连帧）
    {
        struct Lcg {
            unsigned s = 12345u;
            int next(int lo, int hi)
            {
                s = s * 1664525u + 1013904223u;
                return lo + int((s >> 16) % unsigned(hi - lo + 1));
            }
        };
        auto makeFlatNoise = [](int w, int h, int base, unsigned seed) {
            QImage img(w, h, QImage::Format_BGR888);
            unsigned s = seed;
            for (int y = 0; y < h; ++y) {
                uchar *l = img.scanLine(y);
                for (int x = 0; x < w; ++x) {
                    s = s * 1664525u + 1013904223u;
                    const int v = base + int((s >> 16) % 13) - 6; // ±6 噪声
                    l[x * 3 + 0] = l[x * 3 + 1] = l[x * 3 + 2] = uchar(qBound(0, v, 255));
                }
            }
            return img;
        };
        VideoFx::Options opt;
        opt.denoise = {true, 100}; // β=0.45，时域分量拉满
        const QImage f1 = makeFlatNoise(320, 240, 128, 777);
        const QImage f2 = makeFlatNoise(320, 240, 128, 888);
        const QImage f3 = makeFlatNoise(320, 240, 128, 999);
        const QImage o1 = VideoFx::apply(f1, opt); // 时域首帧=恒等，只有空域引导滤波
        const QImage o2 = VideoFx::apply(f2, opt); // 时域开始平均
        const QImage o3 = VideoFx::apply(f3, opt); // 平均更深
        check("时域降噪：多帧平均进一步压噪（帧3 < 帧1 ×0.92）",
              highFreqNoise(o3) < highFreqNoise(o1) * 0.92,
              highFreqNoise(o3) / highFreqNoise(o1));
        Q_UNUSED(o2);
    }

    // CAS：平坦噪声区不放大（噪声门保留）、近白平坦区不被推过冲（自适应幅度收口）
    {
        unsigned s = 424242u;
        auto makeFlat = [&](int base) {
            QImage img(320, 240, QImage::Format_BGR888);
            for (int y = 0; y < img.height(); ++y) {
                uchar *l = img.scanLine(y);
                for (int x = 0; x < img.width(); ++x) {
                    s = s * 1664525u + 1013904223u;
                    const int v = base + int((s >> 16) % 13) - 6;
                    l[x * 3 + 0] = l[x * 3 + 1] = l[x * 3 + 2] = uchar(qBound(0, v, 255));
                }
            }
            return img;
        };
        VideoFx::Options opt;
        opt.sharpen = {true, 80};
        const QImage gray = makeFlat(128);
        const QImage gOut = VideoFx::apply(gray, opt);
        check("CAS：平坦噪声区不被锐化放大（≤×1.25）",
              highFreqNoise(gOut) <= highFreqNoise(gray) * 1.25,
              highFreqNoise(gOut) / highFreqNoise(gray));
        const QImage white = makeFlat(250); // 课件白底近白区
        const QImage wOut = VideoFx::apply(white, opt);
        check("CAS：近白平坦区均值不升（防过冲，Δ≤2）",
              meanLum(wOut) <= meanLum(white) + 2.0, meanLum(wOut) - meanLum(white));
    }

    // ===== 负载降级阶梯（2026-11-06）：L1 砍降噪 / L2 降 1280 / L3 砍锐化 / L4 整链旁路 =====
    {
        VideoFx::Options opt;
        opt.vivid = {true, 50};
        opt.denoise = {true, 50};
        opt.tone = {true, 50};
        opt.sharpen = {true, 50};
        // L4：整链旁路——播放器的底线是"不卡"
        VideoFx::setDegradeLevel(4);
        check("阶梯 L4：整链旁路输出=原图", VideoFx::apply(scene, opt) == scene);
        // L1：降噪被砍——只开降噪时等于直通
        VideoFx::setDegradeLevel(1);
        VideoFx::Options denOnly;
        denOnly.denoise = {true, 80};
        check("阶梯 L1：降噪被砍（只开降噪→原图）", VideoFx::apply(scene, denOnly) == scene);
        // L2：1920 宽源被压到 1280 工作档
        VideoFx::setDegradeLevel(2);
        QImage wide = makeScene(1920, 400);
        const QImage outL2 = VideoFx::apply(wide, opt);
        check("阶梯 L2：工作档降到 1280", outL2.width() == 1280, outL2.width());
        // L3：锐化也被砍——只开锐化时等于直通
        VideoFx::setDegradeLevel(3);
        VideoFx::Options sharpOnly;
        sharpOnly.sharpen = {true, 80};
        check("阶梯 L3：锐化被砍（只开锐化→原图）", VideoFx::apply(scene, sharpOnly) == scene);
        // 复位后恢复
        VideoFx::setDegradeLevel(0);
        check("阶梯 复位：级数归零", VideoFx::degradeLevel() == 0,
              VideoFx::degradeLevel());
        const QImage outS = VideoFx::apply(scene, sharpOnly);
        check("阶梯 复位：锐化恢复真实处理", !(outS == scene));
    }

    // ===== 空域/时域分工（2026-11-06）：静止确认后空域收缩，降噪能力由时域接棒 =====
    {
        QImage base(320, 240, QImage::Format_BGR888);
        for (int y = 0; y < base.height(); ++y) {
            uchar *l = base.scanLine(y);
            for (int x = 0; x < base.width(); ++x)
                l[x * 3 + 0] = l[x * 3 + 1] = l[x * 3 + 2] = 128;
        }
        VideoFx::Options opt;
        opt.denoise = {true, 100};
        unsigned s2 = 555u;
        double hfLast = 0, hfRaw = 0;
        for (int i = 0; i < 100; ++i) {
            QImage f = base; // 同底不同噪声
            for (int y = 0; y < 240; ++y) {
                uchar *l = f.scanLine(y);
                for (int x = 0; x < 320; ++x) {
                    s2 = s2 * 1664525u + 1013904223u;
                    const int v = 128 + int((s2 >> 16) % 13) - 6;
                    l[x * 3 + 0] = l[x * 3 + 1] = l[x * 3 + 2] = uchar(qBound(0, v, 255));
                }
            }
            if (i == 0)
                hfRaw = highFreqNoise(f); // 含噪输入做基准（纯平底是 0，不能当分母）
            hfLast = highFreqNoise(VideoFx::apply(f, opt));
        }
        // 100 帧静止：时域平均已收敛，空域虽收缩到 35% 仍应把噪声压到 0.55× 以下
        check("空域/时域分工：静止 100 帧后噪声 ≤0.55×（降噪能力不丢）",
              hfLast < hfRaw * 0.55, hfLast / hfRaw);
    }

    // ===== 时域幻影回归（2026-11-06）：移动人物块不得拖旧位置残影 =====
    // 旧版全局均值 gate：人物只占画面几个百分点，动得再明显均值也几乎不变 → 时域
    // 把人拖在旧位置叠出双重影像。像素级门控后：人物块跟当前帧，旧位置照常恢复背景。
    {
        auto paint = [](QImage &img, int px) {
            for (int y = 0; y < img.height(); ++y) {
                uchar *l = img.scanLine(y);
                for (int x = 0; x < img.width(); ++x) {
                    const int v = (x >= px && x < px + 32 && y >= 100 && y < 132) ? 200 : 100;
                    l[x * 3 + 0] = l[x * 3 + 1] = l[x * 3 + 2] = uchar(v);
                }
            }
        };
        QImage f(320, 240, QImage::Format_BGR888);
        VideoFx::Options opt;
        opt.denoise = {true, 100}; // β=0.45，时域分量拉满
        paint(f, 40);
        for (int i = 0; i < 30; ++i) {
            paint(f, 40 + i * 8); // 人物每帧右移 8px（1/8 图上 1 块/帧）
            VideoFx::apply(f, opt); // 就地处理（BGR888 无缩放时返回同一缓冲）
        }
        paint(f, 40 + 30 * 8);
        const QImage out = VideoFx::apply(f, opt).convertToFormat(QImage::Format_Grayscale8);
        const int freshTrail = out.pixel(266, 115) & 0xFF; // 人物 1 帧前刚离开（264~271）：新旧行为分岔点
        const int oldPos = out.pixel(44, 115) & 0xFF;      // 30 帧前的起点（远期残影）
        const int person = out.pixel(280, 115) & 0xFF;     // 人物当前位置内部
        const int farBg = out.pixel(160, 50) & 0xFF;       // 远处静止背景
        check("幻影回归：人物刚离开的位置无残影（≤108，旧全局 gate≈120 会挂）",
              freshTrail <= 108, freshTrail);
        check("幻影回归：人物远期旧位置无残影（≤115）", oldPos <= 115, oldPos);
        check("幻影回归：人物当前位置保持清晰（≥185）", person >= 185, person);
        check("幻影回归：远处背景正常（95~105）", farBg >= 95 && farBg <= 105, farBg);
    }

    if (g_fail == 0)
        std::printf("\n全部用例通过\n");
    else
        std::printf("\n%d 个用例失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
