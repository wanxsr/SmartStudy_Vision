#include "remaster.h"

#include "enhanceagent.h"
#include "mediautils.h"
#include "denoisepreset.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QtConcurrent>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cstring>
#include <memory>

// ===== AI 画质重制管线实现 =====
// 线程约定：start() 把 runAll 丢进 QtConcurrent；所有 QProcess 无父对象、只在
// 工作线程创建/等待/杀灭/析构；cancel() 只置 m_cancelled——阻塞等待全部用短超时
// 轮询，保证取消请求在 ~100ms 内被工作线程看到并自行收尾（不跨线程碰 QProcess，
// 这是 2026-09-12 第十五轮 SummaryGenerator ntdll 崩溃的同款防线）。
// encodeLoop 只推进与记 m_error，不 emit；成败/取消的 finished 统一由 start() 发出。

namespace {

// 分块大小（帧）：插帧/超分段按块过外部 exe（它们只吃文件序列）。
// 240 帧 = 30fps 下 8 秒，1080p BMP 落盘约 1.4GB/块，量级可控、进度颗粒度也够细。
constexpr int kChunkFrames = 240;

QString num(double v)
{
    return QString::number(v, 'f', 3);
}

// 任意 QImage → 紧凑 bgr24 字节（rawvideo 管线要求行宽=宽×3，无对齐填充）
QByteArray packedBgr(const QImage &img)
{
    QImage m = img;
    if (m.format() != QImage::Format_BGR888)
        m = m.convertToFormat(QImage::Format_BGR888);
    const int row = m.width() * 3;
    if (m.bytesPerLine() == row)
        return QByteArray(reinterpret_cast<const char *>(m.constBits()),
                          qint64(row) * m.height());
    QByteArray out(qint64(row) * m.height(), Qt::Uninitialized);
    for (int y = 0; y < m.height(); ++y)
        std::memcpy(out.data() + qint64(y) * row, m.constScanLine(y), size_t(row));
    return out;
}

// ---- 时域降噪（离线专属）：运动门控的指数时间平滑 ----
// 静止画面多帧平均把压缩噪斑/颗粒相互抵消（播放端为实时只能空域降噪，干净度不及）；
// 运动门控：帧均差大 → 平滑系数趋 0（当场跟随原帧），不产生拖影。
class TemporalSmoother
{
public:
    explicit TemporalSmoother(double strength)
        : m_strength(std::clamp(strength, 0.0, 1.0))
    {
    }

    QImage apply(const QImage &in)
    {
        if (m_strength <= 0.0)
            return in;
        QImage bgr = in.format() == QImage::Format_BGR888
                         ? in
                         : in.convertToFormat(QImage::Format_BGR888);
        const cv::Mat cur(bgr.height(), bgr.width(), CV_8UC3, bgr.bits(), bgr.bytesPerLine());
        if (!m_has) {
            m_smooth = cur.clone();
            m_has = true;
            return bgr;
        }
        cv::Mat diff;
        cv::absdiff(cur, m_smooth, diff);
        const double motion = cv::mean(diff)[0];      // 0~255 均差
        const double gate = std::clamp(motion / 10.0, 0.0, 1.0); // ≥10 视为全运动
        const double beta = m_strength * (1.0 - gate);
        if (beta < 0.02) {
            m_smooth = cur.clone(); // 运动中：跟随原帧，不积累
            return bgr;
        }
        cv::addWeighted(m_smooth, beta, cur, 1.0 - beta, 0, m_smooth);
        // 逐行拷贝：m_smooth 是 clone 的连续 Mat（行距=宽×3），QImage 行距按 4 字节
        // 对齐——宽≡2 (mod 4)（854×480、1366×768…）时两者不等，整块 memcpy 会从
        // 第 2 行起错位成斜切花屏且静默写进成片
        QImage out(m_smooth.cols, m_smooth.rows, QImage::Format_BGR888);
        for (int y = 0; y < m_smooth.rows; ++y)
            std::memcpy(out.scanLine(y), m_smooth.ptr(y),
                        size_t(m_smooth.cols) * 3);
        return out;
    }

private:
    double m_strength;
    bool m_has = false;
    cv::Mat m_smooth;
};

} // namespace

namespace Remaster {

// ---- 工具定位 ----

static QString locateTool(const char *relDir, const char *exeName, const char *envName)
{
    QStringList cands;
    if (qEnvironmentVariableIsSet(envName))
        cands << QString::fromLocal8Bit(qgetenv(envName)) + QStringLiteral("/") + exeName;
    const QDir ad(QCoreApplication::applicationDirPath());
    cands << ad.filePath(QStringLiteral("%1/%2").arg(relDir, exeName))                // 部署布局
          << ad.filePath(QStringLiteral("../../tools/%1/%2").arg(relDir, exeName))   // 开发布局
          << QStringLiteral("tools/%1/%2").arg(relDir, exeName);                     // 探针 CWD
    for (const QString &c : cands) {
        const QFileInfo fi(c);
        if (fi.exists() && fi.isFile())
            return QDir::toNativeSeparators(fi.absoluteFilePath());
    }
    return QString();
}

QString locateRealesrgan()
{
    static const QString cached =
        locateTool("realesrgan", "realesrgan-ncnn-vulkan.exe", "SSV_REALESRGAN");
    return cached;
}

QString locateRife()
{
    static const QString cached = locateTool("rife", "rife-ncnn-vulkan.exe", "SSV_RIFE");
    return cached;
}

bool nvencAvailable()
{
    static const int cached = [] {
        const QString ff = MediaUtils::findFfmpeg();
        if (ff.isEmpty())
            return 0;
        QProcess p;
        p.start(ff, { QStringLiteral("-v"), QStringLiteral("error"),
                      QStringLiteral("-f"), QStringLiteral("lavfi"),
                      QStringLiteral("-i"), QStringLiteral("color=black:s=256x256:d=0.2"),
                      QStringLiteral("-c:v"), QStringLiteral("hevc_nvenc"),
                      QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-") });
        if (!p.waitForFinished(10000))
            return 0;
        return (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) ? 1 : 0;
    }();
    return cached == 1;
}

bool vulkanDenoiseAvailable()
{
    static const int cached = [] {
        const QString ff = MediaUtils::findFfmpeg();
        if (ff.isEmpty())
            return 0;
        QProcess p;
        p.start(ff, { QStringLiteral("-v"), QStringLiteral("error"),
                      QStringLiteral("-init_hw_device"), QStringLiteral("vulkan=vk"),
                      QStringLiteral("-f"), QStringLiteral("lavfi"),
                      QStringLiteral("-i"), QStringLiteral("testsrc2=size=256x256:d=0.2"),
                      QStringLiteral("-vf"),
                      QStringLiteral("format=yuv420p,hwupload,nlmeans_vulkan=1.0:3:3,"
                                     "hwdownload,format=yuv420p"),
                      QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-") });
        if (!p.waitForFinished(15000))
            return 0;
        return (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) ? 1 : 0;
    }();
    return cached == 1;
}

void warmupHardwareProbes()
{
    // 后台线程预热两枚探针（各 10~15s 上限）：GUI 线程首调命中缓存零阻塞。
    // QtConcurrent 线程池容量足够，不与解码/编码任务抢池（预热在启动期完成）
    (void)QtConcurrent::run([] {
        nvencAvailable();
        vulkanDenoiseAvailable();
    });
}

// 副本配置指纹：与重制参数相关的全部设置——任一变化缓存键即变、旧副本自动失效
static QString configurationSalt()
{
    QSettings s;
    QStringList fxParts;
    fxParts << s.value(QStringLiteral("enhance/mode"), QStringLiteral("agent")).toString();
    const char *stages[] = { "vivid", "denoise", "tone", "sharpen" };
    for (const char *st : stages)
        fxParts << QStringLiteral("%1=%2/%3")
                       .arg(st)
                       .arg(s.value(QStringLiteral("enhance/%1On").arg(st), false).toBool() ? 1 : 0)
                       .arg(s.value(QStringLiteral("enhance/%1Strength").arg(st), 50).toInt());
    QStringList p;
    p << QStringLiteral("rm1") << fxParts.join(QLatin1Char(','));
    p << (s.value(QStringLiteral("remaster/temporalOn"), true).toBool() ? QStringLiteral("t1")
                                                                       : QStringLiteral("t0"))
       << QString::number(s.value(QStringLiteral("remaster/temporalStrength"), 0.35).toDouble(),
                          'f', 2)
       << (s.value(QStringLiteral("remaster/deband"), false).toBool() ? QStringLiteral("d1")
                                                                     : QStringLiteral("d0"))
       << (s.value(QStringLiteral("remaster/deblock"), false).toBool() ? QStringLiteral("b1")
                                                                      : QStringLiteral("b0"))
       << (s.value(QStringLiteral("remaster/srOn"), false).toBool()
               ? s.value(QStringLiteral("remaster/srModel"),
                         QStringLiteral("realesr-animevideov3-x2")).toString()
               : QString())
       << QString::number(s.value(QStringLiteral("remaster/srTile"), 0).toInt()) // tile 影响分块边界产物，入指纹
       << (s.value(QStringLiteral("remaster/interpOn"), false).toBool()
               ? QString::number(s.value(QStringLiteral("remaster/interpFps"), 60.0).toDouble(),
                                 'f', 1)
               : QString())
       << (s.value(QStringLiteral("remaster/nlmeansOn"), false).toBool() ? QStringLiteral("n1")
                                                                        : QStringLiteral("n0"));
    return p.join(QLatin1Char('|'));
}

// 副本缓存路径：配置指纹 + 音轨降噪维度（入队时降噪开关开着 → 副本音轨过降噪链，
// 与不带的副本内容不同，必须分开缓存；播放器查找时两个可能路径都探测）。
// a1 副本音轨烧的是 DenoisePreset::buildDenoiseChain()——依赖 denoise/mode|strength|
// model 三键，必须并入指纹（画质审计 Bug4：缺了则改降噪设置后旧 a1 副本不失效，
// findRemasterCopy 先探测 a1 → 永远播旧参数副本）
QString remasterCachePath(const QString &videoPath, bool audioDenoise)
{
    QString salt = configurationSalt();
    if (audioDenoise) {
        const QString chain = DenoisePreset::buildDenoiseChain(); // 含档位+模型回退口径
        const QFileInfo modelFi(DenoisePreset::locateRnnoiseModel());
        const QString modelStamp =
            modelFi.exists() ? QString::number(modelFi.lastModified().toMSecsSinceEpoch())
                             : QStringLiteral("nomodel");
        salt += QStringLiteral("|a1|%1|%2")
                    .arg(QString::number(qHash(chain)), modelStamp);
    } else {
        salt += QStringLiteral("|a0");
    }
    const QString key = MediaUtils::cacheKey(videoPath, salt);
    return QDir::temp().filePath(QStringLiteral("ssv_remaster_%1.mkv").arg(key));
}

int scaleOfModel(const QString &model)
{
    const QString m = model.toLower();
    if (m.endsWith(QStringLiteral("-x3")))
        return 3;
    if (m.contains(QStringLiteral("x4"))) // x4plus / -x4 / General_x4_v3 等命名全兼容
        return 4;
    return 2;
}

// ---- 媒体探测 ----

MediaInfo probeMedia(const QString &ffmpeg, const QString &media)
{
    MediaInfo mi;
    QProcess p;
    p.start(ffmpeg, { QStringLiteral("-hide_banner"), QStringLiteral("-i"), media });
    p.waitForFinished(15000);
    const QString err = QString::fromLocal8Bit(p.readAllStandardError());
    const auto mDur = QRegularExpression(QStringLiteral("Duration: (\\d+):(\\d+):(\\d+(?:\\.\\d+)?)"))
                          .match(err);
    if (mDur.hasMatch())
        mi.durationSec = mDur.captured(1).toDouble() * 3600.0 + mDur.captured(2).toDouble() * 60.0
                         + mDur.captured(3).toDouble();
    const auto mDim = QRegularExpression(QStringLiteral("Video:.*?(\\d{2,5})x(\\d{2,5})")).match(err);
    if (mDim.hasMatch()) {
        mi.width = mDim.captured(1).toInt();
        mi.height = mDim.captured(2).toInt();
    }
    auto mFps = QRegularExpression(QStringLiteral("(\\d+(?:\\.\\d+)?)\\s*fps")).match(err);
    if (!mFps.hasMatch())
        mFps = QRegularExpression(QStringLiteral("(\\d+(?:\\.\\d+)?)\\s*tbr")).match(err);
    if (mFps.hasMatch())
        mi.fps = mFps.captured(1).toDouble();
    mi.ok = mi.width > 0 && mi.height > 0 && mi.fps > 0.0;
    return mi;
}

// ---- 管线 ----

Pipeline::Pipeline(QObject *parent)
    : QObject(parent)
{
}

Pipeline::~Pipeline()
{
    // 工作线程 lambda 捕获 this：析构必须等它结束（否则 finished/成员访问悬垂）。
    // stopAll/窗体关闭路径不等待直接析构时，这里兜底。
    m_cancelled = true;
    m_future.waitForFinished();
}

void Pipeline::start()
{
    if (m_future.isRunning())
        return; // 单发：上一次还没结束（队列串行下不应发生）
    m_cancelled = false;
    const Request req = m_req;
    m_future = QtConcurrent::run([this, req]() {
        // 离线管线强制 L0（画质审计 Bug2）：副本增强不受播放器负载降级影响
        VideoFx::setOfflinePipeline(true);
        m_error.clear();
        const QString ff = MediaUtils::findFfmpeg();
        if (ff.isEmpty()) {
            m_error = QStringLiteral("未找到 ffmpeg，无法执行 AI 画质处理");
        } else if (req.superres && locateRealesrgan().isEmpty()) {
            m_error = QStringLiteral("未找到 realesrgan-ncnn-vulkan（tools/realesrgan）");
        } else if (req.interp && locateRife().isEmpty()) {
            m_error = QStringLiteral("未找到 rife-ncnn-vulkan（tools/rife）");
        }
        if (m_error.isEmpty())
            m_info = probeMedia(ff, req.sourcePath);
        if (m_error.isEmpty() && !m_info.ok)
            m_error = QStringLiteral("无法解析输入视频：%1").arg(req.sourcePath);

        if (m_error.isEmpty()) {
            // 最终分辨率/帧率与总帧数（进度基准）。
            // 编码器要求偶数分辨率：统一在此裁偶（奇数宽/高的源在无超分路径会原样出帧
            // → libx264/nvenc 报错，R6 边界审查修复）
            m_outW = (m_info.width * (req.superres ? req.srScale : 1)) & ~1;
            m_outH = (m_info.height * (req.superres ? req.srScale : 1)) & ~1;
            m_outFps = req.interp ? qMax(1.0, req.interpFps) : m_info.fps;
            const double ratio = req.interp ? m_outFps / m_info.fps : 1.0;
            double dur = m_info.durationSec;
            if (req.endSec > req.startSec)
                dur = req.endSec - req.startSec;
            else if (req.startSec > 0)
                dur = qMax(0.0, m_info.durationSec - req.startSec);
            m_totalOutFrames = qint64(dur * m_info.fps * ratio) + 1;
            m_doneOutFrames = 0;
            m_workDir = QDir::temp().filePath(
                QStringLiteral("ssv_remaster_%1_%2")
                    .arg(QCoreApplication::applicationPid())
                    .arg(QDateTime::currentMSecsSinceEpoch() & 0xffffff));
            QDir().mkpath(m_workDir);
            emit progress(0, QStringLiteral("处理中"));
            encodeLoop();
        }
        // ---- 统一收尾（工作线程）：杀进程并等真正退出 → 清场 → 报结果 ----
        for (QProcess *p : { m_dec, m_enc, m_ai }) {
            if (p && p->state() != QProcess::NotRunning) {
                p->kill();
                p->waitForFinished(3000);
            }
        }
        for (QProcess *p : { m_dec, m_enc, m_ai })
            delete p;
        m_dec = m_enc = m_ai = nullptr;
        if (!m_workDir.isEmpty()) {
            QDir(m_workDir).removeRecursively();
            m_workDir.clear();
        }
        VideoFx::setOfflinePipeline(false); // 管线收尾：恢复播放器负载降级语义
        if (m_cancelled) {
            QFile::remove(req.outputPath + QStringLiteral(".part"));
            emit finished(false, QStringLiteral("已取消"));
            return;
        }
        if (!m_error.isEmpty()) {
            QFile::remove(req.outputPath + QStringLiteral(".part"));
            emit finished(false, m_error);
            return;
        }
        const QString part = req.outputPath + QStringLiteral(".part");
        QFile::remove(req.outputPath);
        if (!QFile::rename(part, req.outputPath)) {
            emit finished(false, QStringLiteral("输出改名失败：%1").arg(req.outputPath));
            return;
        }
        emit progress(100, QStringLiteral("完成"));
        emit finished(true, QString());
    });
}

void Pipeline::cancel()
{
    m_cancelled = true; // 工作线程轮询到后自行 kill/清场
}

bool Pipeline::report(double ratioDone, const QString &stage)
{
    emit progress(int(std::clamp(ratioDone, 0.0, 1.0) * 100.0), stage);
    return !m_cancelled;
}

// 等待解码 pipe 出现 ≥need 字节；返回 false=流结束且不足一帧
static bool fillFrom(QProcess *dec, QByteArray &buf, qint64 need)
{
    while (buf.size() < need) {
        if (dec->state() != QProcess::Running)
            return buf.size() >= need;
        if (!dec->waitForReadyRead(100)) {
            if (dec->state() != QProcess::Running)
                return buf.size() >= need;
            continue; // 超时但仍在运行（编码端反压）：继续等
        }
        buf += dec->readAllStandardOutput();
    }
    return true;
}

void Pipeline::encodeLoop()
{
    const QString ff = MediaUtils::findFfmpeg();
    const Request &req = m_req;
    const bool trim = req.endSec > req.startSec || req.startSec > 0;
    const double durSec = req.endSec > req.startSec
                              ? (req.endSec - req.startSec)
                              : qMax(0.001, m_info.durationSec - req.startSec);
    const QString part = req.outputPath + QStringLiteral(".part");

    // ---- 编码进程：rawvideo pipe 进，音轨取源（按范围裁剪，时长与视频一致） ----
    QStringList enc { QStringLiteral("-y"),  QStringLiteral("-v"),
                      QStringLiteral("error"), QStringLiteral("-f"),
                      QStringLiteral("rawvideo"), QStringLiteral("-pix_fmt"),
                      QStringLiteral("bgr24"),
                      QStringLiteral("-s"), QStringLiteral("%1x%2").arg(m_outW).arg(m_outH),
                      QStringLiteral("-r"), num(m_outFps),
                      QStringLiteral("-i"), QStringLiteral("pipe:0") };
    if (trim)
        enc << QStringLiteral("-ss") << num(req.startSec);
    enc << QStringLiteral("-i") << req.sourcePath;
    if (trim)
        enc << QStringLiteral("-t") << num(durSec);
    enc << QStringLiteral("-map") << QStringLiteral("0:v:0")
        << QStringLiteral("-map") << QStringLiteral("1:a:0?");
    if (!req.encodeVf.isEmpty())
        enc << QStringLiteral("-vf") << req.encodeVf;
    if (!req.encodeAf.isEmpty()) {
        enc << QStringLiteral("-af") << req.encodeAf << QStringLiteral("-c:a")
            << QStringLiteral("aac") << QStringLiteral("-b:a") << QStringLiteral("192k");
    } else {
        enc << QStringLiteral("-c:a") << QStringLiteral("copy");
    }
    if (req.nvenc && nvencAvailable()) {
        // 导出 mp4 用 h264（兼容面与旧 libx264 一致）；mkv 副本用 hevc（更省体积）
        const bool hevc = req.outputPath.endsWith(QStringLiteral(".mkv"), Qt::CaseInsensitive);
        enc << QStringLiteral("-c:v")
            << (hevc ? QStringLiteral("hevc_nvenc") : QStringLiteral("h264_nvenc"))
            << QStringLiteral("-preset") << QStringLiteral("p4")
            << QStringLiteral("-rc") << QStringLiteral("vbr")
            << QStringLiteral("-cq") << QStringLiteral("21")
            << QStringLiteral("-b:v") << QStringLiteral("0");
    } else {
        enc << QStringLiteral("-c:v") << QStringLiteral("libx264")
            << QStringLiteral("-preset") << QStringLiteral("veryfast")
            << QStringLiteral("-crf") << QStringLiteral("20");
    }
    enc << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p");
    // .part 扩展名 ffmpeg 认不出封装格式（降噪副本踩过的同款坑）：显式指定。
    // mkv→matroska；其余（mp4）→mp4。
    enc << QStringLiteral("-f")
        << (req.outputPath.endsWith(QStringLiteral(".mkv"), Qt::CaseInsensitive)
                ? QStringLiteral("matroska")
                : QStringLiteral("mp4"));
    if (req.outputPath.endsWith(QStringLiteral(".mp4"), Qt::CaseInsensitive))
        enc << QStringLiteral("-movflags") << QStringLiteral("+faststart");
    enc << part;

    // ---- 解码进程：源 → bgr24 pipe（-ss 前置快进；可选 GPU 非局部均值精降噪） ----
    const bool useNlmeans = req.nlmeansDenoise && vulkanDenoiseAvailable();
    QStringList dec { QStringLiteral("-v"), QStringLiteral("error"),
                      QStringLiteral("-nostdin"),
                      // 按源速率输出（画质审计 Bug3，长视频 OOM 修复）：解码本可达数百
                      // fps，远快于增强+编码消费；Qt QProcess 无读缓冲上限（QWindowsPipeReader
                      // 持续抽干、setReadBufferSize 不存在），原始帧会以 GB/s 堆进内存。
                      // -re 把解码压回源帧率（≈消费上限），堆积速率差降到近零——慢而不炸。
                      // 副本生成本来就是实时级任务，总耗时不受影响
                      QStringLiteral("-re") };
    if (useNlmeans) {
        // Vulkan 滤镜需要显式 hwdevice：解码帧上载 GPU 降噪后下载回 CPU 侧再出 pipe。
        // 插在超分之前（超分会放大噪声，先降噪收益最大）
        dec << QStringLiteral("-init_hw_device") << QStringLiteral("vulkan=vk")
            << QStringLiteral("-filter_hw_device") << QStringLiteral("vk");
    }
    if (trim)
        dec << QStringLiteral("-ss") << num(req.startSec);
    dec << QStringLiteral("-i") << req.sourcePath;
    if (trim)
        dec << QStringLiteral("-t") << num(durSec);
    if (useNlmeans) {
        dec << QStringLiteral("-vf")
            << QStringLiteral("format=yuv420p,hwupload,nlmeans_vulkan=3:5:3,"
                              "hwdownload,format=yuv420p,format=bgr24");
    }
    dec << QStringLiteral("-f") << QStringLiteral("rawvideo")
        << QStringLiteral("-pix_fmt") << QStringLiteral("bgr24")
        << QStringLiteral("pipe:1");

    const bool needChunks = req.interp || req.superres; // AI 段只吃文件序列 → 分块
    const double interpRatio = req.interp ? m_outFps / m_info.fps : 1.0;

    m_enc = new QProcess();
    m_enc->start(ff, enc);
    if (!m_enc->waitForStarted(10000)) {
        m_error = QStringLiteral("编码器启动失败（ffmpeg）");
        return;
    }
    m_dec = new QProcess();
    m_dec->start(ff, dec);
    if (!m_dec->waitForStarted(10000)) {
        m_error = QStringLiteral("解码器启动失败（ffmpeg）");
        return;
    }

    TemporalSmoother smoother(req.temporalDenoise ? req.temporalStrength : 0.0);
    std::unique_ptr<EnhanceAgent> agent;
    if (req.enhance && req.fxAgentDriven)
        agent = std::make_unique<EnhanceAgent>(); // 副本：管线内逐帧自动调参
    const qint64 frameBytes = qint64(m_info.width) * m_info.height * 3;
    const qint64 outFrameBytes = qint64(m_outW) * m_outH * 3;
    QByteArray buf;
    QElapsedTimer progressT;
    progressT.start();

    // 一帧出处理结果并写编码器；返回 false=应终止（取消/尺寸错误/编码器已死）
    auto emitFrame = [&](const QImage &f) -> bool {
        if (m_enc->state() != QProcess::Running) {
            // 编码器启动后即死（NVENC 中途异常/输出盘满/编码参数不被本机 ffmpeg
            // 接受）：及时终止，不再把整部片子白解完才在收尾报错
            m_errTail += m_enc->readAllStandardError();
            m_error = QStringLiteral("编码进程提前退出，重制中止");
            return false;
        }
        QImage out;
        if (m_req.enhance) {
            if (agent)
                // maxDim=0 全分辨率：管线按源分辨率校验帧字节数，默认实时上限
                // 会把长边 >1920 的源缩帧导致"帧字节数不匹配"整单失败
                out = agent->process(f, qint64((m_doneOutFrames / m_outFps) * 1000.0), 0);
            else
                out = VideoFx::apply(f, m_req.fx, 0); // 离线全分辨率
        } else {
            out = f;
        }
        const QByteArray raw = packedBgr(out);
        if (raw.size() != outFrameBytes) {
            m_error = QStringLiteral("内部错误：帧字节数不匹配 %1≠%2").arg(raw.size()).arg(outFrameBytes);
            return false;
        }
        m_enc->write(raw);
        ++m_doneOutFrames;
        if (progressT.elapsed() > 500) {
            progressT.restart();
            report(double(m_doneOutFrames) / double(qMax<qint64>(1, m_totalOutFrames)),
                   QStringLiteral("重制中"));
        }
        return !m_cancelled;
    };

    auto consumeFrame = [&](QImage frame) -> bool {
        if (frame.width() != m_outW || frame.height() != m_outH)
            frame = frame.copy(0, 0, qMin(frame.width(), m_outW), qMin(frame.height(), m_outH));
        if (m_req.temporalDenoise)
            frame = smoother.apply(frame);
        return emitFrame(frame);
    };

    if (!needChunks) {
        // ---- 快路径：解码 pipe →（时域→增强）→ 编码 pipe，零落盘 ----
        while (!m_cancelled) {
            if (!fillFrom(m_dec, buf, frameBytes))
                break; // EOF
            QImage img(reinterpret_cast<const uchar *>(buf.constData()), m_info.width,
                       m_info.height, m_info.width * 3, QImage::Format_BGR888);
            QImage frame = img.copy(); // 脱离 buf（后续帧会覆写这段内存）
            buf.remove(0, frameBytes);
            if (!consumeFrame(frame))
                break;
            m_errTail += m_enc->readAllStandardError();
            if (m_errTail.size() > 16384)
                m_errTail = m_errTail.right(8192);
        }
    } else {
        // ---- 分块路径：解码→BMP → [RIFE 插帧] → [Real-ESRGAN 超分] → 增强 → 编码 ----
        const QString inDir = m_workDir + QStringLiteral("/in");
        const QString midDir = m_workDir + QStringLiteral("/mid");
        const QString outDir = m_workDir + QStringLiteral("/out");
        QDir().mkpath(inDir);
        QDir().mkpath(midDir);
        QDir().mkpath(outDir);
        int chunk = 0;
        while (!m_cancelled && m_error.isEmpty()) {
            // 1) 读一块源帧写 BMP（realesrgan 的 stb 直读 BMP，落盘比 PNG 快数倍）
            int n = 0;
            for (; n < kChunkFrames; ++n) {
                if (!fillFrom(m_dec, buf, frameBytes))
                    break; // EOF
                QImage img(reinterpret_cast<const uchar *>(buf.constData()), m_info.width,
                           m_info.height, m_info.width * 3, QImage::Format_BGR888);
                if (!img.copy().save(QStringLiteral("%1/%2.bmp").arg(inDir).arg(n, 5, 10, QLatin1Char('0')),
                                     "BMP")) {
                    m_error = QStringLiteral("帧落盘失败（磁盘空间不足？）");
                    break;
                }
                buf.remove(0, frameBytes);
            }
            if (n == 0 || !m_error.isEmpty())
                break; // 源结束 / 出错
            ++chunk;
            const QString base = QStringLiteral("已处理 %1 帧").arg(m_doneOutFrames);
            if (req.interp) {
                if (n >= 2) {
                    report(double(m_doneOutFrames) / qMax<qint64>(1, m_totalOutFrames),
                           QStringLiteral("AI插帧 第%1块").arg(chunk));
                    const int outN = qMax(1, int(std::lround(n * interpRatio)));
                    m_ai = new QProcess();
                    m_ai->start(locateRife(),
                                { QStringLiteral("-i"), inDir, QStringLiteral("-o"), midDir,
                                  QStringLiteral("-n"), QString::number(outN),
                                  QStringLiteral("-m"),
                                  QFileInfo(locateRife()).absolutePath()
                                      + QStringLiteral("/rife-v4.6") });
                    while (m_ai->state() == QProcess::Running && !m_cancelled)
                        m_ai->waitForFinished(200);
                    const bool ok = m_ai->exitStatus() == QProcess::NormalExit
                                    && m_ai->exitCode() == 0 && !m_cancelled;
                    const QString aiErr = QString::fromLocal8Bit(m_ai->readAllStandardError());
                    delete m_ai;
                    m_ai = nullptr;
                    if (!ok) {
                        m_error = QStringLiteral("AI插帧失败：%1").arg(aiErr.right(200));
                        break;
                    }
                } else {
                    // 单帧尾块：无相邻帧可插，原样复制保持序列完整（内容自动识别，扩展名随意）
                    QFile::copy(inDir + QStringLiteral("/00000.bmp"),
                                midDir + QStringLiteral("/00000.png"));
                }
            }
            if (req.superres) {
                report(double(m_doneOutFrames) / qMax<qint64>(1, m_totalOutFrames),
                       QStringLiteral("AI超分 第%1块").arg(chunk));
                m_ai = new QProcess();
                QStringList srArgs { QStringLiteral("-i"), req.interp ? midDir : inDir,
                                     QStringLiteral("-o"), outDir,
                                     QStringLiteral("-n"), req.srModel,
                                     QStringLiteral("-s"), QString::number(req.srScale),
                                     QStringLiteral("-f"), QStringLiteral("png") };
                if (req.srTile > 0)
                    srArgs << QStringLiteral("-t") << QString::number(req.srTile);
                m_ai->start(locateRealesrgan(), srArgs);
                while (m_ai->state() == QProcess::Running && !m_cancelled)
                    m_ai->waitForFinished(200);
                const bool ok = m_ai->exitStatus() == QProcess::NormalExit
                                && m_ai->exitCode() == 0 && !m_cancelled;
                const QString aiErr = QString::fromLocal8Bit(m_ai->readAllStandardError());
                delete m_ai;
                m_ai = nullptr;
                if (!ok) {
                    m_error = QStringLiteral("AI超分失败（显存不足可把 tile 调到 256）：%1")
                                  .arg(aiErr.right(200));
                    break;
                }
                const QDir od(outDir);
                for (const QFileInfo &fi :
                     od.entryInfoList({ QStringLiteral("*.png") }, QDir::Files, QDir::Name)) {
                    QImage f(fi.absoluteFilePath());
                    if (f.isNull())
                        continue;
                    f = f.convertToFormat(QImage::Format_BGR888);
                    if ((f.width() | f.height()) & 1) // 编码器要偶数分辨率：裁掉多出的 1px
                        f = f.copy(0, 0, f.width() & ~1, f.height() & ~1);
                    if (!consumeFrame(f))
                        break;
                }
                for (const QFileInfo &fi : od.entryInfoList(QDir::Files))
                    QFile::remove(fi.absoluteFilePath());
            } else {
                const QDir src(req.interp ? midDir : inDir);
                const QStringList filters = req.interp ? QStringList { QStringLiteral("*.png") }
                                                       : QStringList { QStringLiteral("*.bmp") };
                for (const QFileInfo &fi :
                     src.entryInfoList(filters, QDir::Files, QDir::Name)) {
                    QImage f(fi.absoluteFilePath());
                    if (f.isNull())
                        continue;
                    f = f.convertToFormat(QImage::Format_BGR888);
                    if (!consumeFrame(f))
                        break;
                }
            }
            // 3) 清块目录（下一块复用）
            for (const QFileInfo &fi : QDir(inDir).entryInfoList(QDir::Files))
                QFile::remove(fi.absoluteFilePath());
            for (const QFileInfo &fi : QDir(midDir).entryInfoList(QDir::Files))
                QFile::remove(fi.absoluteFilePath());
            if (chunk > 200000)
                break; // 硬性保险（总帧数估算异常时防死循环）
        }
    }

    if (m_cancelled || !m_error.isEmpty())
        return;

    // ---- 收尾：关编码器 stdin，等它把尾帧写出 ----
    if (m_dec) {
        m_dec->kill();
        m_errTail += QString::fromLocal8Bit(m_dec->readAllStandardError());
    }
    if (m_enc) {
        m_enc->closeWriteChannel();
        while (m_enc->state() == QProcess::Running && !m_cancelled)
            m_enc->waitForFinished(200);
        m_errTail += QString::fromLocal8Bit(m_enc->readAllStandardError());
    }
    if (m_cancelled)
        return;
    if (m_enc && (m_enc->exitStatus() != QProcess::NormalExit || m_enc->exitCode() != 0)) {
        m_error = QStringLiteral("编码失败（退出码 %1）：%2")
                      .arg(m_enc->exitCode())
                      .arg(m_errTail.right(300));
        return;
    }
    if (m_doneOutFrames <= 0)
        m_error = QStringLiteral("没有得到任何输出帧（源无法解码或格式不支持，%1）")
                      .arg(m_errTail.right(200));
}

} // namespace Remaster
