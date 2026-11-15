// ===== AI 画质重制管线（离线）：解码 → [插帧 RIFE] → [超分 Real-ESRGAN] → 增强/时域 → NVENC 编码 =====
// 一次流水线服务两个入口：
//   ① 导出对话框勾「画质增强」——真链导出（OpenCV 全分辨率逐帧，所见即所得，
//      替代旧 eq/hqdn3d/unsharp 近似滤镜串），可选叠加 AI 超分/插帧；
//   ② 任务队列 TaskOp::Remaster「AI画质副本」——生成增强副本（mkv），完成后无缝换源。
// 外部进程：ffmpeg（解码+编码，MediaUtils::findFfmpeg）、realesrgan-ncnn-vulkan、
// rife-ncnn-vulkan（tools/realesrgan、tools/rife，缺失时对应段不可用而非整体失败）。
// 线程模型：start() 起 QtConcurrent 工作线程阻塞推进；cancel() 只置原子标志
// （绝不跨线程碰 QProcess——2026-09-12 第十五轮 SummaryGenerator 崩溃的教训），
// 工作线程在轮询间隙自行 kill 并收尾。
#ifndef REMASTER_H
#define REMASTER_H

#include <QFuture>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>

#include "videoenhancer.h"

class QProcess; // 全局前置声明（命名空间内写 "class QProcess *" 会声明出 Remaster::QProcess）

namespace Remaster {

// ---- 工具定位（缓存结果） ----
// realesrgan-ncnn-vulkan.exe：设置路径 → exe 旁 tools/realesrgan → 开发目录 tools/realesrgan
QString locateRealesrgan();
// rife-ncnn-vulkan.exe：同上，目录 tools/rife
QString locateRife();
// NVENC 是否可用（hevc_nvenc 试编码 0.2s 探针，进程内缓存结果）
bool nvencAvailable();
// Vulkan 滤镜（nlmeans_vulkan GPU 非局部均值降噪）是否可用（试跑 0.2s 探针，进程内缓存）
bool vulkanDenoiseAvailable();
// 硬件能力预热（画质审计 Bug5）：两枚探针在后台线程先跑一遍——首次 GUI 调用命中
// 缓存不再阻塞 10~15s（设置页构造/点导出时假死的根因）。main.cpp 启动时触发。
void warmupHardwareProbes();

// 副本缓存路径：%TEMP%/ssv_remaster_<键>.mkv；键=路径+大小+mtime+配置指纹+音轨降噪位。
// 配置（增强参数/时域/去色带/超分/插帧/音轨降噪）一变键即变，旧副本天然失效（与降噪副本同约定）。
// 查找副本时 audioDenoise 取"生成时降噪开关状态"未知，可两个取值各探测一次。
QString remasterCachePath(const QString &videoPath, bool audioDenoise = false);

// 从完整模型名推断实际放大倍率（-x2/-x3/-x4 后缀或 x4plus 系固定 4，默认 2）。
// 供输出分辨率计算（管线 -s 与调用方预估一致）。
int scaleOfModel(const QString &model);

// 一个重制请求
struct Request
{
    QString sourcePath;     // 输入视频（也用作音轨来源）
    QString outputPath;     // 最终输出；管线写 output.part 完成后原子改名

    // 处理范围（秒；0,0 = 全片）。导出自定义范围用；副本=全片
    double startSec = 0.0;
    double endSec = 0.0;

    // 增强段（OpenCV 真链，全分辨率）
    bool enhance = false;
    VideoFx::Options fx;    // enhance=true 时生效（智能=Agent 快照 / 手动=滑杆）
    bool fxAgentDriven = false; // true=管线内自持 EnhanceAgent 逐帧调参（副本，非当前片的导出）

    // 离线专属：时域降噪（播放端为实时只能空域；离线带运动门控的多帧平均，干净度更高）
    bool temporalDenoise = false;
    double temporalStrength = 0.35; // 0~1
    // GPU 精降噪（nlmeans_vulkan 非局部均值，解码侧滤镜）：传统算法降噪质量标杆，
    // 噪点重的老片源收益大；较慢且吃显存，默认关。工具不可用时自动跳过（不报错）
    bool nlmeansDenoise = false;

    // AI 段（工具缺失时 start 直接报错，调用方应先用 locate* 检查过）
    bool superres = false;
    QString srModel = QStringLiteral("realesr-animevideov3-x2"); // 完整模型名（含倍率后缀）
    int srScale = 2;      // 输出放大倍率（2/3/4，与模型后缀一致；x4plus 系固定 4）
    int srTile = 0;       // ncnn tile（0=auto；显存紧张（游戏同开）建议 256）

    bool interp = false;  // 插帧（RIFE）
    double interpFps = 60.0;

    // 编码侧附加滤镜串（导出端拼装：烧录字幕 subtitles=... 等；副本为空）
    QString encodeVf;
    QString encodeAf;     // 音频滤镜（降噪链）；空=-c:a copy
    bool nvenc = true;    // hevc_nvenc（探测失败自动回退 libx264）
};

// 媒体探测结果（ffmpeg -i stderr 解析）
struct MediaInfo
{
    bool ok = false;
    int width = 0, height = 0;
    double fps = 25.0;
    double durationSec = 0.0;
};

MediaInfo probeMedia(const QString &ffmpeg, const QString &media);

// ---- 管线 ----
class Pipeline : public QObject
{
    Q_OBJECT
public:
    explicit Pipeline(QObject *parent = nullptr);
    ~Pipeline() override;

    void setRequest(const Request &r) { m_req = r; }

public slots:
    void start();   // 异步：起工作线程，结果经 finished 返回
    void cancel();  // 线程安全：仅置标志，工作线程自行收尾（不碰 QProcess）

signals:
    void progress(int percent, const QString &stage);
    void finished(bool ok, const QString &error);

private:
    void encodeLoop();  // 工作线程主体（只推进与记 m_error，不 emit）
    bool report(double ratioDone, const QString &stage);

    Request m_req;
    std::atomic<bool> m_cancelled { false };
    QString m_workDir;
    QString m_error;                  // encodeLoop 失败原因（start() 统一上报）
    QProcess *m_dec = nullptr;  // 解码进程（rawvideo pipe）
    QProcess *m_enc = nullptr;  // 编码进程（rawvideo pipe → 输出）
    QProcess *m_ai = nullptr;   // 当前 AI 段进程（rife/realesrgan，分块）
    QString m_errTail;                // 编码器/解码器 stderr 尾巴（失败时报因）

    // 探测/进度缓存（仅工作线程触碰）
    MediaInfo m_info;
    int m_outW = 0, m_outH = 0;  // 最终输出分辨率（超分后）
    double m_outFps = 25.0;      // 最终输出帧率（插帧后）
    qint64 m_totalOutFrames = 0;
    qint64 m_doneOutFrames = 0;
    QFuture<void> m_future;      // 工作线程句柄：析构时置取消并等待，防 this 悬垂
};

} // namespace Remaster

#endif // REMASTER_H
