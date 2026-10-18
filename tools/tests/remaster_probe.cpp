// ===== AI 画质重制管线端到端探针（离线，链真实 remaster/videoenhancer/enhanceagent）=====
// 合成测试视频 → 分别跑：纯增强 / 增强+时域 / 超分x2 / 插帧60 / 全组合 / 自定义范围，
// 校验输出存在、可解码、分辨率/帧率/时长符合预期。RTX 4060 实机验证用。
// 用法: bash tools/remaster_probe.sh
#include "remaster.h"

#include "mediautils.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>

#include <cstdio>

using namespace Remaster;

static int g_fail = 0;

static void check(const char *name, bool cond, const QString &detail = QString())
{
    std::printf("[%s] %s  %s\n", cond ? "PASS" : "FAIL", name, detail.toUtf8().constData());
    if (!cond)
        ++g_fail;
}

// 生成测试视频：320x240 @24fps 4s，testsrc2+噪声（有运动有纹理），带音轨
static QString makeTestVideo(const QString &ff, const QString &path)
{
    QProcess p;
    p.start(ff, { QStringLiteral("-y"), QStringLiteral("-v"), QStringLiteral("error"),
                  QStringLiteral("-f"), QStringLiteral("lavfi"),
                  QStringLiteral("-i"),
                  QStringLiteral("testsrc2=size=320x240:rate=24:duration=4"),
                  QStringLiteral("-f"), QStringLiteral("lavfi"),
                  QStringLiteral("-i"), QStringLiteral("sine=frequency=440:duration=4"),
                  QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
                  QStringLiteral("-c:v"), QStringLiteral("libx264"),
                  QStringLiteral("-preset"), QStringLiteral("veryfast"),
                  QStringLiteral("-c:a"), QStringLiteral("aac"),
                  QStringLiteral("-shortest"), path });
    p.waitForFinished(60000);
    return QFileInfo(path).exists() && p.exitCode() == 0 ? QString() : QString::fromLocal8Bit(p.readAllStandardError());
}

// 跑一档请求并等待完成（带超时）
struct RunResult
{
    bool ok = false;
    QString error;
    int lastPercent = -1;
    QString lastStage;
};

static RunResult runPipe(Pipeline &pipe, const Request &req, int timeoutSec)
{
    RunResult r;
    QEventLoop loop;
    QObject::connect(&pipe, &Pipeline::progress,
                     [&](int pct, const QString &stage) {
                         r.lastPercent = pct;
                         r.lastStage = stage;
                     });
    QObject::connect(&pipe, &Pipeline::finished,
                     [&](bool ok, const QString &err) {
                         r.ok = ok;
                         r.error = err;
                         loop.quit();
                     });
    pipe.setRequest(req);
    pipe.start();
    QTimer::singleShot(timeoutSec * 1000, &loop, &QEventLoop::quit);
    loop.exec();
    return r;
}

// 输出文件体检：分辨率/帧率/时长
static MediaInfo statMedia(const QString &ff, const QString &media)
{
    return probeMedia(ff, media);
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString work = QCoreApplication::applicationDirPath();
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty()) {
        std::printf("[FATAL] 未找到 ffmpeg\n");
        return 2;
    }
    std::printf("ffmpeg: %s\nrealesrgan: %s\nrife: %s\nnvenc: %s\nvulkanDenoise: %s\n",
                ff.toUtf8().constData(), locateRealesrgan().toUtf8().constData(), locateRife().toUtf8().constData(),
                nvencAvailable() ? "yes" : "no", vulkanDenoiseAvailable() ? "yes" : "no");

    const QString src = work + QStringLiteral("/src.mp4");
    const QString err = makeTestVideo(ff, src);
    if (!err.isEmpty()) {
        std::printf("[FATAL] 生成测试视频失败: %s\n", err.toUtf8().constData());
        return 2;
    }
    const MediaInfo si = statMedia(ff, src);
    check("前置：测试视频 320x240@24", si.ok && si.width == 320 && si.height == 240
                                        && si.fps > 23 && si.fps < 25,
          QStringLiteral("%1x%2@%3").arg(si.width).arg(si.height).arg(si.fps));

    auto fxAll = [] {
        VideoFx::Options o;
        o.vivid = { true, 40 };
        o.denoise = { true, 40 };
        o.tone = { true, 40 };
        o.sharpen = { true, 40 };
        return o;
    };

    { // 1) 纯增强（真链）+ NVENC
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_enh.mp4");
        rq.enhance = true;
        rq.fx = fxAll();
        const RunResult r = runPipe(pipe, rq, 300);
        check("1 纯增强：完成", r.ok, r.error);
        const MediaInfo mi = statMedia(ff, rq.outputPath);
        check("1 纯增强：尺寸/帧率不变", mi.ok && mi.width == 320 && mi.height == 240
                                            && mi.fps > 23 && mi.fps < 25,
              QStringLiteral("%1x%2@%3").arg(mi.width).arg(mi.height).arg(mi.fps));
        check("1 纯增强：时长≈4s", qAbs(mi.durationSec - 4.0) < 0.5,
              QString::number(mi.durationSec, 'f', 2));
    }
    { // 2) 增强 + 时域降噪 + 去色带滤镜（编码侧）+ GPU 精降噪（解码侧 nlmeans_vulkan）
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_tmp.mp4");
        rq.enhance = true;
        rq.fx = fxAll();
        rq.temporalDenoise = true;
        rq.temporalStrength = 0.4;
        rq.nlmeansDenoise = vulkanDenoiseAvailable(); // 工具可用才启用（与主程序同语义）
        rq.encodeVf = QStringLiteral("deband=0.03:0.03:0.03:0.03:16");
        const RunResult r = runPipe(pipe, rq, 300);
        check("2 增强+时域+去色带+nlmeans：完成", r.ok, r.error);
        check("2 输出存在", QFileInfo::exists(rq.outputPath));
    }
    { // 2b) general-x4v3 模型（真人/通用档）单测
        if (QFileInfo::exists(QFileInfo(locateRealesrgan()).absolutePath()
                              + QStringLiteral("/models/RealESRGAN_General_x4_v3.param"))) {
            Pipeline pipe;
            Request rq;
            rq.sourcePath = src;
            rq.outputPath = work + QStringLiteral("/out_gen.mp4");
            rq.superres = true;
            rq.srModel = QStringLiteral("RealESRGAN_General_x4_v3");
            rq.srScale = Remaster::scaleOfModel(rq.srModel);
            rq.srTile = 256;
            const RunResult r = runPipe(pipe, rq, 600);
            check("2b general-x4v3：完成", r.ok, r.error);
            const MediaInfo mi = statMedia(ff, rq.outputPath);
            check("2b general-x4v3：1280x960（x4）",
                  mi.ok && mi.width == 1280 && mi.height == 960,
                  QStringLiteral("%1x%2").arg(mi.width).arg(mi.height));
        } else {
            std::printf("[跳过] 2b general-x4v3：models/RealESRGAN_General_x4_v3.param 不存在\n");
        }
    }
    { // 3) 超分 x2
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_sr.mp4");
        rq.superres = true;
        rq.srModel = QStringLiteral("realesr-animevideov3-x2");
        rq.srScale = 2;
        rq.srTile = 256;
        const RunResult r = runPipe(pipe, rq, 600);
        check("3 超分x2：完成", r.ok, r.error);
        const MediaInfo mi = statMedia(ff, rq.outputPath);
        check("3 超分x2：640x480", mi.ok && mi.width == 640 && mi.height == 480,
              QStringLiteral("%1x%2").arg(mi.width).arg(mi.height));
    }
    { // 4) 插帧 24→60
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_interp.mp4");
        rq.interp = true;
        rq.interpFps = 60.0;
        const RunResult r = runPipe(pipe, rq, 600);
        check("4 插帧60：完成", r.ok, r.error);
        const MediaInfo mi = statMedia(ff, rq.outputPath);
        check("4 插帧60：fps≈60", mi.ok && mi.fps > 58 && mi.fps < 62,
              QString::number(mi.fps, 'f', 2));
        check("4 插帧60：时长≈4s（时长不因插帧改变）", qAbs(mi.durationSec - 4.0) < 0.5,
              QString::number(mi.durationSec, 'f', 2));
    }
    { // 5) 全组合：插帧+超分+增强+时域
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_all.mkv");
        rq.enhance = true;
        rq.fx = fxAll();
        rq.temporalDenoise = true;
        rq.superres = true;
        rq.srModel = QStringLiteral("realesr-animevideov3-x2");
        rq.srScale = 2;
        rq.srTile = 256;
        rq.interp = true;
        rq.interpFps = 48.0;
        const RunResult r = runPipe(pipe, rq, 900);
        check("5 全组合：完成", r.ok, r.error);
        const MediaInfo mi = statMedia(ff, rq.outputPath);
        check("5 全组合：640x480@48", mi.ok && mi.width == 640 && mi.height == 480
                                         && mi.fps > 46 && mi.fps < 50,
              QStringLiteral("%1x%2@%3").arg(mi.width).arg(mi.height).arg(mi.fps));
    }
    { // 5b) Agent 驱动增强（fxAgentDriven：管线内自持 EnhanceAgent 逐帧调参）
        // 覆盖"非当前视频生成副本"的真实路径——Agent 在离线无预算下全片评估+锁定
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_agent.mp4");
        rq.enhance = true;
        rq.fxAgentDriven = true;
        const RunResult r = runPipe(pipe, rq, 600);
        check("5b Agent驱动：完成", r.ok, r.error);
        const MediaInfo mi = statMedia(ff, rq.outputPath);
        check("5b Agent驱动：尺寸/帧率不变", mi.ok && mi.width == 320 && mi.height == 240,
              QStringLiteral("%1x%2").arg(mi.width).arg(mi.height));
    }
    { // 6) 自定义范围 1s~3s（音视频同步裁剪）
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_range.mp4");
        rq.enhance = true;
        rq.fx = fxAll();
        rq.startSec = 1.0;
        rq.endSec = 3.0;
        const RunResult r = runPipe(pipe, rq, 300);
        check("6 范围1-3s：完成", r.ok, r.error);
        const MediaInfo mi = statMedia(ff, rq.outputPath);
        check("6 范围1-3s：时长≈2s", qAbs(mi.durationSec - 2.0) < 0.4,
              QString::number(mi.durationSec, 'f', 2));
    }
    { // 6b) 奇数尺寸源（321x239）：无超分路径也要裁偶成功（R6 边界审查）
        const QString oddSrc = work + QStringLiteral("/src_odd.mp4");
        {
            QProcess p;
            p.start(ff, { QStringLiteral("-y"), QStringLiteral("-v"), QStringLiteral("error"),
                          QStringLiteral("-f"), QStringLiteral("lavfi"),
                          QStringLiteral("-i"),
                          QStringLiteral("testsrc2=size=321x239:rate=24:duration=1"),
                          QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
                          QStringLiteral("-c:v"), QStringLiteral("libx264"),
                          QStringLiteral("-preset"), QStringLiteral("veryfast"),
                          oddSrc });
            p.waitForFinished(30000);
        }
        if (QFileInfo::exists(oddSrc)) {
            Pipeline pipe;
            Request rq;
            rq.sourcePath = oddSrc;
            rq.outputPath = work + QStringLiteral("/out_odd.mp4");
            rq.enhance = true;
            rq.fx = fxAll();
            const RunResult r = runPipe(pipe, rq, 300);
            check("6b 奇数源：完成（自动裁偶）", r.ok, r.error);
            const MediaInfo mi = statMedia(ff, rq.outputPath);
            check("6b 奇数源：320x238（偶数）", mi.ok && mi.width == 320 && mi.height == 238,
                  QStringLiteral("%1x%2").arg(mi.width).arg(mi.height));
        } else {
            std::printf("[跳过] 6b 奇数源：测试视频生成失败\n");
        }
    }
    { // 7) 取消：启动后立即取消，应干净退出（无 .part 残留）
        Pipeline pipe;
        Request rq;
        rq.sourcePath = src;
        rq.outputPath = work + QStringLiteral("/out_cancel.mp4");
        rq.enhance = true;
        rq.fx = fxAll();
        pipe.setRequest(rq);
        QEventLoop loop;
        QString err;
        bool ok = true;
        QObject::connect(&pipe, &Pipeline::finished, [&](bool o, const QString &e) {
            ok = o;
            err = e;
            loop.quit();
        });
        pipe.start();
        pipe.cancel();
        QTimer::singleShot(30000, &loop, &QEventLoop::quit);
        loop.exec();
        check("7 取消：干净退出", !ok && !QFileInfo::exists(rq.outputPath)
                                    && !QFileInfo::exists(rq.outputPath + QStringLiteral(".part")),
              err);
    }

    std::printf(g_fail ? "\n%d 项失败\n" : "\n全部通过\n", g_fail);
    return g_fail ? 1 : 0;
}
