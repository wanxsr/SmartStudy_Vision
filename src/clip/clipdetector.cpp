#include "clipdetector.h"

#include <QRegularExpression>

#include <algorithm>
#include <cmath>

// ============================ 关键词断点 ============================
namespace {

inline QString shortLabel(const QString &text, int maxLen)
{
    QString t = text.trimmed();
    t.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
    if (t.size() > maxLen)
        t = t.left(maxLen).trimmed() + QStringLiteral("…");
    return t;
}

} // namespace

QVector<Clip> detectKeywordClips(const QString &videoPath,
                                 const QVector<Subtitle::Cue> &cues,
                                 const QStringList &keywords)
{
    QVector<Clip> clips;
    if (cues.isEmpty())
        return clips;

    QStringList kws;
    for (const QString &raw : keywords) {
        for (const QString &piece : raw.split(QRegularExpression(QStringLiteral("[，,、;；\\s]+")),
                                              Qt::SkipEmptyParts))
            kws << piece.trimmed();
    }
    kws.removeAll(QString());

    const bool useKeywords = !kws.isEmpty();
    qint64 prevEnd = -1;
    for (const Subtitle::Cue &cue : cues) {
        if (!cue.isValid())
            continue;

        if (useKeywords) {
            bool matched = false;
            for (const QString &kw : kws) {
                if (cue.text.contains(kw, Qt::CaseInsensitive)) {
                    matched = true;
                    break;
                }
            }
            if (!matched)
                continue;
            Clip c;
            c.start = cue.start;
            c.end = cue.end;
            c.type = Clip::Keyword;
            c.label = QStringLiteral("[%1] %2").arg(kws.join(QStringLiteral("/")),
                                                    shortLabel(cue.text, 30));
            clips << c;
        } else {
            // 段落间隔：与上一条字幕空档 >= 1.5s，视为进入新小节
            if (prevEnd < 0 || cue.start - prevEnd >= 1500) {
                Clip c;
                c.start = cue.start;
                c.end = cue.end;
                c.type = Clip::Scene;
                c.label = shortLabel(cue.text, 30);
                clips << c;
            }
        }
        prevEnd = cue.end;
    }
    Q_UNUSED(videoPath);
    return clips;
}

// ============================ HSV 场景检测 ============================
SceneChangeDetector::SceneChangeDetector(float threshold)
    : m_threshold(threshold)
{
    std::fill(std::begin(m_hist), std::end(m_hist), 0.0f);
}

SceneChangeDetector::~SceneChangeDetector() = default;

namespace {
// RGB(0..255) -> 色相角度 0..360
inline float hueOf(int r, int g, int b)
{
    const float rf = r / 255.0f;
    const float gf = g / 255.0f;
    const float bf = b / 255.0f;
    const float maxv = std::max({rf, gf, bf});
    const float minv = std::min({rf, gf, bf});
    const float d = maxv - minv;
    if (d < 1e-5f)
        return -1.0f; // 无彩色
    float h = 0.0f;
    if (maxv == rf)
        h = 60.0f * std::fmod((gf - bf) / d, 6.0f);
    else if (maxv == gf)
        h = 60.0f * ((bf - rf) / d + 2.0f);
    else
        h = 60.0f * ((rf - gf) / d + 4.0f);
    if (h < 0)
        h += 360.0f;
    return h;
}
} // namespace

void SceneChangeDetector::computeHistogram(const QImage &src, float *out) const
{
    for (int i = 0; i < 16; ++i)
        out[i] = 0.0f;

    // 缩到小尺寸（保留宽高比），显著降低逐像素开销
    QImage small = src;
    if (small.isNull())
        return;
    if (small.width() > 64) {
        const int th = qMax(1, small.height() * 64 / small.width());
        small = small.scaled(64, th, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    }
    small = small.convertToFormat(QImage::Format_RGB32);

    const int w = small.width();
    const int h = small.height();
    float satSum = 0.0f;
    int count = 0;
    for (int y = 0; y < h; ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(small.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = line[x];
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            const int maxv = qMax(r, qMax(g, b));
            const int minv = qMin(r, qMin(g, b));
            const float sat = maxv == 0 ? 0.0f : static_cast<float>(maxv - minv) / maxv;
            const float val = maxv / 255.0f;
            satSum += sat;
            if (sat < 0.12f || val < 0.08f) {
                // 低饱和/近黑：计入"灰"bin(15)，避免亮度噪声扰动色相
                out[15] += 1.0f;
                ++count;
                continue;
            }
            const float hue = hueOf(r, g, b);
            int bin = static_cast<int>(hue / 24.0f); // 0..14
            if (bin > 14)
                bin = 14;
            if (bin < 0)
                bin = 15;
            out[bin] += 1.0f;
            ++count;
        }
    }
    if (count <= 0)
        return;
    for (int i = 0; i < 16; ++i)
        out[i] /= static_cast<float>(count);
}

float SceneChangeDetector::addFrame(const QImage &frame)
{
    float cur[16];
    computeHistogram(frame, cur);

    if (!m_hasPrev) {
        std::copy(std::begin(cur), std::end(cur), std::begin(m_hist));
        m_hasPrev = true;
        return 0.0f;
    }

    float diff = 0.0f;
    for (int i = 0; i < 16; ++i)
        diff += std::fabs(cur[i] - m_hist[i]);
    diff *= 0.5f; // 0..1

    // 始终以当前帧为新基准；单次大幅跳变即超出阈值，判定为场景切换
    std::copy(std::begin(cur), std::end(cur), std::begin(m_hist));
    return diff;
}

void SceneChangeDetector::reset()
{
    m_hasPrev = false;
}
