// ===== ASR 公共辅助：整条音频一次性抽取缓存。
//        滚动识别会按窗口反复取音频，若每次都让 ffmpeg 从视频重抽(0.3~0.8s/次)，
//        跳转重锚就会多一段可观延迟。这里把全片转成 16kHz 单声道 wav 缓存到临时目录，
//        之后所有窗口直接从缓存 wav 切片（近乎零成本）。缓存键 = 路径+大小+mtime。
#ifndef ASRHELPERS_H
#define ASRHELPERS_H

#include <QPair>
#include <QVector>

#include "silencestore.h" // SilenceRange

namespace AsrHelpers {

// 返回缓存的 16k wav 全路径；失败返回空串（调用方回退为直接从媒体抽取）。
// 写入采用"临时文件+原子重命名"，并在完整性校验失败时自动重建。
QString ensureCachedWav(const QString &mediaPath, qint64 durationMs);

// 缓存若已就绪(存在且大小与时长匹配)返回其路径，否则空串——
// 严格防止拿到正在写入的半截缓存（否则切出的音频错位、识别必然错乱）。
QString cachedWavPathIfReady(const QString &mediaPath, qint64 durationMs);

// 删除该视频的整片音频缓存（含半截 .part）。移除课程/彻底清理时调用；
// 若此刻恰好有切片进程在读，Windows 上删除会静默失败，遗留文件由系统临时目录清理兜底。
void removeCachedWav(const QString &mediaPath);

// 从 source 切出窗口音频：fromCache=true(16k wav 缓存)时 PCM 流复制瞬时完成；
// false(直接切媒体文件)时转码为 16k 单声道。失败返回空串。
QString sliceWindow(const QString &sourcePath, qint64 startMs, qint64 durationMs,
                    const QString &ffmpeg, bool fromCache, bool *ok);

// 对音频做 silencedetect，返回人声(非静音)区间（秒）。
// 供 ASR 剔除配乐/片头音乐区的幻觉 token；解析失败返回空表（调用方不过滤）。
QVector<QPair<double, double>> speechSpansOfAudio(const QString &audioPath,
                                                  const QString &ffmpeg);

} // namespace AsrHelpers

#endif // ASRHELPERS_H
