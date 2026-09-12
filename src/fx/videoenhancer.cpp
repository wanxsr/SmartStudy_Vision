#include "videoenhancer.h"

#include <QVector>

#include <algorithm>

namespace {

inline QRgb clampRgb(int r, int g, int b, int a)
{
    return qRgba(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255), a);
}

inline int rc(const QRgb &p) { return qRed(p); }
inline int gc(const QRgb &p) { return qGreen(p); }
inline int bc(const QRgb &p) { return qBlue(p); }
inline int ac(const QRgb &p) { return qAlpha(p); }

// 滤镜运算的长边上限：超过该尺寸才降采样（1080p 源不再被缩小，避免降噪后发虚）。
// 滤镜已放后台线程 + -O2，1920 内逐像素足够流畅。
constexpr int kMaxFxDim = 1920;

} // namespace

namespace VideoFx {

QImage apply(const QImage &src, const Options &opt)
{
    if (src.isNull() || (!opt.vivid && !opt.denoise))
        return src;

    const bool vivid = opt.vivid;
    const bool denoise = opt.denoise;

    // 关键：先降采样，再 convertToFormat + 逐像素。此前是先全分辨率转 ARGB，
    // 高清源(1080p/4K)每帧一次全分辨率转换本身就会超时，是丢帧主因之一。
    QImage small = src;
    if (qMax(src.width(), src.height()) > kMaxFxDim) {
        small = src.scaled(kMaxFxDim, kMaxFxDim, Qt::KeepAspectRatio,
                           Qt::SmoothTransformation);
    }
    QImage img = small.convertToFormat(QImage::Format_ARGB32);
    const int w = img.width();
    const int h = img.height();
    if (w <= 0 || h <= 0)
        return src;

    // ---- pass 1：饱和度 + 对比度（逐像素点运算） ----
    if (vivid) {
        const int cont = 112;  // 对比度 ~1.12x
        const int satR = 132;  // 饱和度 ~1.32x（以 /100 计，>100 增强）
        for (int y = 0; y < h; ++y) {
            QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x = 0; x < w; ++x) {
                QRgb p = line[x];
                const int r = rc(p);
                const int g = gc(p);
                const int b = bc(p);
                const int gray = (r + g + b) / 3;
                // 饱和度：朝相反于灰度的方向拉
                const int sr = (r - gray) * satR / 100 + gray;
                const int sg = (g - gray) * satR / 100 + gray;
                const int sb = (b - gray) * satR / 100 + gray;
                // 对比度
                const int cr = ((sr - 128) * cont) / 100 + 128;
                const int cg = ((sg - 128) * cont) / 100 + 128;
                const int cb = ((sb - 128) * cont) / 100 + 128;
                line[x] = clampRgb(cr, cg, cb, ac(p));
            }
        }
    }

    // ---- pass 2：可分离 [1,2,1] 高斯去噪（在工作画布上） ----
    if (denoise) {
        // 水平方向 -> tmp
        QVector<QRgb> tmp(w * h);
        for (int y = 0; y < h; ++y) {
            const QRgb *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
            QRgb *out = tmp.data() + static_cast<qint64>(y) * w;
            for (int x = 0; x < w; ++x) {
                const QRgb l = line[qMax(0, x - 1)];
                const QRgb c = line[x];
                const QRgb r = line[qMin(w - 1, x + 1)];
                out[x] = clampRgb((rc(l) + 2 * rc(c) + rc(r) + 2) >> 2,
                                  (gc(l) + 2 * gc(c) + gc(r) + 2) >> 2,
                                  (bc(l) + 2 * bc(c) + bc(r) + 2) >> 2,
                                  ac(c));
            }
        }
        // 垂直方向 -> 写回 img（先缓存行指针，避免内层循环逐像素 scanLine）
        QVector<QRgb *> rows(h);
        for (int y = 0; y < h; ++y)
            rows[y] = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < w; ++x) {
            for (int y = 0; y < h; ++y) {
                const QRgb t = tmp[static_cast<qint64>(qMax(0, y - 1)) * w + x];
                const QRgb c = tmp[static_cast<qint64>(y) * w + x];
                const QRgb b = tmp[static_cast<qint64>(qMin(h - 1, y + 1)) * w + x];
                rows[y][x]
                    = clampRgb((rc(t) + 2 * rc(c) + rc(b) + 2) >> 2,
                               (gc(t) + 2 * gc(c) + gc(b) + 2) >> 2,
                               (bc(t) + 2 * bc(c) + bc(b) + 2) >> 2,
                               ac(c));
            }
        }
    }

    return img;
}

} // namespace VideoFx
