// ===== 模糊度/块效应标定探针（frameanalyzer 检测指标的经验尺）=====
// 用途：改动 blur/blockiness 的映射或阈值时，跑一遍看各合成内容的实测值。
// 编译运行：参照 tools/enhanceagent_selftest.sh 的 g++ 命令，把本文件与
//   src/fx/frameanalyzer.cpp 链接（无需 enhanceagent/videoenhancer）。
#include "frameanalyzer.h"
#include <QImage>
#include <QDir>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <cstdio>
#include <cmath>
#include <random>

using namespace FrameAnalysis;

static double edgeMeanEm(const QImage &frame) // 复刻 analyze 内部逻辑，打印 em 供标定
{
    QImage small = frame;
    if (qMax(small.width(), small.height()) > 320)
        small = small.scaled(320, 320, Qt::KeepAspectRatio, Qt::FastTransformation);
    small = small.convertToFormat(QImage::Format_BGR888);
    cv::Mat bgr(small.height(), small.width(), CV_8UC3, small.bits(), small.bytesPerLine());
    cv::Mat lab; cv::cvtColor(bgr, lab, cv::COLOR_BGR2Lab);
    std::vector<cv::Mat> ch; cv::split(lab, ch);
    const cv::Mat &L = ch[0];
    cv::Mat gx, gy;
    cv::Sobel(L, gx, CV_16S, 1, 0, 3);
    cv::Sobel(L, gy, CV_16S, 0, 1, 3);
    cv::Mat mag; cv::addWeighted(cv::abs(gx), 1.0, cv::abs(gy), 1.0, 0, mag, CV_16S);
    cv::Mat mag8; cv::convertScaleAbs(mag, mag8);
    cv::Mat edgeMask; cv::threshold(mag8, edgeMask, 24, 255, cv::THRESH_BINARY);
    const double edgePix = cv::countNonZero(edgeMask);
    if (edgePix < L.total() * 0.002) return -1;
    return cv::mean(mag8, edgeMask)[0];
}

constexpr int kW = 320, kH = 240;
static QImage makeBw()
{
    QImage img(kW, kH, QImage::Format_RGB888);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const int v = ((x / 8 + y / 8) % 2) ? 190 : 70;
            img.setPixel(x, y, qRgb(v, v, v));
        }
    return img;
}
static QImage blurRound(const QImage &src, int rounds)
{
    QImage img = src;
    for (int i = 0; i < rounds; ++i)
        img = img.scaled(kW / 2, kH / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                  .scaled(kW, kH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return img;
}

int main()
{
    auto report = [](const char *name, const QImage &f) {
        const auto feats = analyze(f);
        std::printf("%-24s em=%7.1f  blur=%.3f  blockiness=%.3f\n", name, edgeMeanEm(f),
                    feats.blur, feats.blockiness);
    };
    report("sharp checkerboard", makeBw());
    report("blur 1x", blurRound(makeBw(), 1));
    report("blur 2x", blurRound(makeBw(), 2));
    report("blur 3x", blurRound(makeBw(), 3));
    QImage grad(kW, kH, QImage::Format_RGB888);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) { const int v = 60 + x * 120 / kW; grad.setPixel(x, y, qRgb(v,v,v)); }
    report("smooth gradient", grad);
    // 真实感：白底+黑字（课件）
    QImage ppt(kW, kH, QImage::Format_RGB888);
    ppt.fill(qRgb(245, 245, 245));
    for (int y = 16; y < kH - 60; y += 16)
        for (int x = 20; x < kW - 40; x += 3)
            ppt.setPixel(x, y, qRgb(30, 30, 30));
    report("ppt text sharp", ppt);
    report("ppt text blur1", blurRound(ppt, 1));
    report("ppt text blur2", blurRound(ppt, 2));
    // 噪声画面（噪点不是模糊）
    QImage noisy = makeBw();
    std::mt19937 rng(42); std::uniform_int_distribution<int> d(-20, 20);
    for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) {
        const QRgb p = noisy.pixel(x, y);
        noisy.setPixel(x, y, qRgb(qBound(0,qRed(p)+d(rng),255), qBound(0,qGreen(p)+d(rng),255), qBound(0,qBlue(p)+d(rng),255)));
    }
    report("noisy sharp checker", noisy);
    return 0;
}
