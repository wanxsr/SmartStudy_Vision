// ===== 真实视频画质 Agent 探针 =====
// 把 ffmpeg 抽出的整段帧序列喂给真实 EnhanceAgent（感知→决策→执行→自检完整闭环），
// 输出：状态流转日志、锁定参数、原始帧 vs 增强帧的综合分对比、前后对比 PNG（含 3 倍放大）。
// 用法: enhance80s_probe <frames_root> <out_dir>
//   frames_root 下需有 s1_hands / s2_flame / s3_bluecard / s4_lab 子目录（tools/enhance80s_probe.sh 抽取）。
#include "enhanceagent.h"
#include "frameanalyzer.h"
#include "videoenhancer.h"

#include <QCoreApplication>
#include <QDir>
#include <QImage>
#include <QString>
#include <QStringList>

#include <cstdio>

namespace {

const char *stateName(int s)
{
    switch (s) {
    case 0: return "Evaluating";
    case 1: return "Locked";
    default: return "UserTuning";
    }
}

void printFeatures(const char *tag, const FrameAnalysis::FrameFeatures &f)
{
    std::printf("    [%s 特征] bright=%.0f contrast=%.1f sharp=%.0f noise=%.2f sat=%.2f "
                "colorful=%.2f overexp=%.3f | screenFrac=%.2f textEdge=%.2f "
                "contentBright=%.0f contentContrast=%.1f\n",
                tag, f.brightness, f.contrast, f.sharpness, f.noise, f.saturation,
                f.colorfulRatio, f.overexposureRatio, f.screenFrac, f.textEdgeFrac,
                f.contentBright, f.contentContrast);
    std::printf("      [黑白位] black=%.0f median=%.0f white=%.0f sampleRatio=%.2f\n",
                f.blackLevel, f.medianLevel, f.whiteLevel, f.sampleRatio);
}

void savePair(const QString &outDir, const QString &scene, const char *tag,
              const QImage &raw, const QImage &enh)
{
    const QString base = outDir + "/" + scene + "_" + tag;
    raw.save(base + "_raw.png");
    enh.save(base + "_enh.png");
    // 3 倍最近邻放大：肉眼判噪点/块效应/振铃用（不改像素内容，只放大）
    raw.scaled(raw.width() * 3, raw.height() * 3, Qt::IgnoreAspectRatio,
               Qt::FastTransformation)
        .save(base + "_raw_x3.png");
    enh.scaled(enh.width() * 3, enh.height() * 3, Qt::IgnoreAspectRatio,
               Qt::FastTransformation)
        .save(base + "_enh_x3.png");
}

void runScene(const QString &root, const QString &outDir, const QString &name, qint64 startMs)
{
    QDir d(root + "/" + name);
    const QStringList frames = d.entryList(QStringList { "f_*.png" }, QDir::Files, QDir::Name);
    if (frames.isEmpty()) {
        std::printf("  [SKIP] %s 无帧\n", name.toUtf8().constData());
        return;
    }

    EnhanceAgent agent;
    agent.clearSceneMemory();
    agent.setStateCallback([&name](int st, const VideoFx::Options &p, const QString &reason) {
        std::printf("    [%s | %s] V=%d D=%d T=%d S=%d | %s\n", name.toUtf8().constData(),
                    stateName(st), p.vivid.strength, p.denoise.strength, p.tone.strength,
                    p.sharpen.strength, reason.toUtf8().constData());
    });

    qint64 pos = startMs;
    double rawTail = 0, enhTail = 0, rawHead = 0;
    int tailN = 0;
    int i = 0;
    int lockCount = 0;
    for (const QString &f : frames) {
        const QImage in(d.filePath(f));
        if (in.isNull())
            continue;
        const double rawScore = FrameAnalysis::compositeScore(FrameAnalysis::analyze(in));
        const QImage out = agent.process(in, pos);
        const double enhScore = FrameAnalysis::compositeScore(FrameAnalysis::analyze(out));
        pos += 40;
        if (i == 0)
            rawHead = rawScore;
        if (i >= frames.size() - 60) { // 尾段 60 帧（锁定后的稳态区间）
            rawTail += rawScore;
            enhTail += enhScore;
            ++tailN;
        }
        if (i == 2) {
            printFeatures("输入#2", FrameAnalysis::analyze(in));
            savePair(outDir, name, "first", in, out);
        }
        if (i == frames.size() - 1) {
            printFeatures("输入末帧", FrameAnalysis::analyze(in));
            savePair(outDir, name, "last", in, out);
        }
        if (agent.state() == EnhanceAgent::Locked)
            ++lockCount;
        ++i;
    }

    const VideoFx::Options applied = agent.lastApplied();
    std::printf("  [SUMMARY %s] %d帧 锁定态帧数=%d 稳态参数 V=%d D=%d T=%d S=%d | "
                "首帧raw分=%.1f 尾段60帧 raw=%.1f enh=%.1f (%+.1f)\n",
                name.toUtf8().constData(), i, lockCount, applied.vivid.strength,
                applied.denoise.strength, applied.tone.strength, applied.sharpen.strength,
                rawHead, rawTail / (tailN ? tailN : 1), enhTail / (tailN ? tailN : 1),
                enhTail / (tailN ? tailN : 1) - rawTail / (tailN ? tailN : 1));
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 3) {
        std::printf("usage: enhance80s_probe <frames_root> <out_dir>\n");
        return 2;
    }
    const QString root = QString::fromLocal8Bit(argv[1]);
    const QString outDir = QString::fromLocal8Bit(argv[2]);
    QDir().mkpath(outDir);

    // 与 tools/enhance80s_probe.sh 的抽取时刻一一对应
    runScene(root, outDir, "s1_hands", 120000);
    runScene(root, outDir, "s2_flame", 237000);
    runScene(root, outDir, "s3_bluecard", 774000);
    runScene(root, outDir, "s4_lab", 1074000);
    return 0;
}
