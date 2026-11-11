// ===== 子项目「知映字幕」烧录工具：把 .srt 字幕烧进画面（整片导出 + 预览片段共用）=====
//        滤镜拼装/路径转义/时间轴平移规则移植自主程序 src/export/exportdialog.cpp
//        （匿名空间小函数，子项目不编译该文件，故带注释溯源复制；实测结论一并保留）。
//        样式与主程序同公式（字号按画面高度 PlayResY=288 基准换算 + fontsdir 喂内置字体）。
#ifndef VIDEOBURNER_H
#define VIDEOBURNER_H

#include <QString>
#include <QtGlobal>

class QProcess;

namespace VideoBurn {

// 媒体基本信息（一次 ffmpeg -i 同时解析出，供烧录字号换算与预览起点计算）
struct MediaInfo
{
    qint64 durationMs = 0; // 失败/非媒体文件返回 0
    int height = 0;        // 画面高度；解析失败返回 0（调用方按 720 兜底）
};

// 同步探测（ffmpeg -i 约 100ms 量级；GUI 线程调用时建议放 QtConcurrent，与主程序同做法）
MediaInfo probeMedia(const QString &path);

// 烧录输出路径：与视频同目录同名 + "_烧录.mp4"
QString burnedPathFor(const QString &videoPath);

// 构造 -vf 参数值：subtitles='<srt>':force_style='...':fontsdir='...'
// 字体/字号来自子工具下拉与数字框（fontSizeBase 为主程序口径的画面基准 px，烧录时按
// 画面高度 PlayResY=288 等比换算）；其余样式取主程序默认（白色、加粗、无描边、底边距 0）
QString buildBurnFilter(const QString &srtPath, const QString &fontFamily, int fontSizeBase,
                        int probedHeight);

// 把 srt 时间轴平移 -startMs 后写到 tmpDir/name（截段烧录对齐用：输入寻址 -ss 后
// 输出时间轴从 0 开始，不平移会把字幕显示成原始绝对时间）；失败返回空串
QString makeShiftedSrt(const QString &srtPath, qint64 startMs, const QString &tmpDir,
                       const QString &name);

// 预览片段临时文件路径（%TEMP% 下，按 视频|字体|字号 哈希命名——同视频同样式直接复用）
QString previewClipPathFor(const QString &videoPath, const QString &fontFamily, int fontSizeBase);

// ms → 秒字符串（ffmpeg -ss/-t 参数用，三位小数）
QString secondsArg(qint64 ms);

// 从 ffmpeg `-progress pipe:1` 的**累积** stdout 缓冲里解析最近一次 out_time_us
//（微秒）。注意：进度行与 stderr 数据都须用累积缓冲解析——readAll 会互相抢数据
//（主程序静音分析踩过的坑）；无有效进度行返回 -1
qint64 outTimeUsFromProgressBuf(const QByteArray &buf);

} // namespace VideoBurn

#endif // VIDEOBURNER_H
