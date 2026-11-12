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

// 探测媒体是否含有音频流（ffmpeg -i 输出解析 "Audio:"）。识别入口预检用：
// 无音轨的视频切片必失败，与其空转出"假成功"不如一开始就明确报错。
// ffmpeg 缺失/探测超时返回 true（放行，让后续路径给出具体错误）。
bool hasAudioStream(const QString &mediaPath, const QString &ffmpeg);

// 返回缓存的 16k wav 全路径；失败返回空串（调用方回退为直接从媒体抽取）。
// 写入采用"临时文件+原子重命名"，并在完整性校验失败时自动重建。
// durationMs = 全片时长（覆盖校验：缓存实际时长必须 ≥ 它，半截缓存重建）。
// errorDetail 非空时带回失败原因（ffmpeg stderr 尾部/系统错误），供界面给出可行动指引
QString ensureCachedWav(const QString &mediaPath, qint64 durationMs,
                        QString *errorDetail = nullptr);

// 缓存若已就绪（存在且实际时长覆盖到 windowEndMs）返回其路径，否则空串——
// 严格防止拿到正在写入的半截缓存（否则切出的音频错位、识别必然错乱）。
// windowEndMs = 本次切片需要覆盖到的末端（窗口起点+窗口长+尾部语境），不依赖
// "全片时长"：批量与分窗两路调用各自传自己的末端，校验语义自动一致。
QString cachedWavPathIfReady(const QString &mediaPath, qint64 windowEndMs);

// 删除该视频的整片音频缓存（含半截 .part）。移除课程/彻底清理时调用；
// 若此刻恰好有切片进程在读，Windows 上删除会静默失败，遗留文件由系统临时目录清理兜底。
void removeCachedWav(const QString &mediaPath);

// 从 source 切出窗口音频：fromCache=true(16k wav 缓存)时 PCM 流复制瞬时完成；
// false(直接切媒体文件)时转码为 16k 单声道。失败返回空串。
// targetDir 非空时切片写到该目录（默认系统临时目录）——SenseVoice 引擎要求
// sherpa 参数路径纯 ASCII（CJK 机器上 8.3 短名也可能含中文），需要把切片与
// 模型放同一目录以"CWD+文件名"方式传参，见 sensevoiceengine::runRange。
QString sliceWindow(const QString &sourcePath, qint64 startMs, qint64 durationMs,
                    const QString &ffmpeg, bool fromCache, bool *ok,
                    const QString &targetDir = QString());

// 对音频做 silencedetect，返回人声(非静音)区间（秒）。
// 供 ASR 剔除配乐/片头音乐区的幻觉 token；noiseDb 为判定门限（-40 保留弱人声 /
// -30 标准 / -20 强过滤，见设置「人声判定灵敏度」）；解析失败返回空表（调用方不过滤）。
QVector<QPair<double, double>> speechSpansOfAudio(const QString &audioPath,
                                                  const QString &ffmpeg,
                                                  double noiseDb = -30.0);

// 清扫系统临时目录里崩溃/断电遗留的 ASR 孤儿文件：窗口切片（生命周期秒~分钟，
// 超 6h 判定属主已不在）与整片缓存的半截 .part（大视频写入也就分钟级，超 24h 判孤儿）。
// 启动时调用一次即可；正在被其他会话使用的文件因年龄阈值不会误删。
void cleanupStaleTempArtifacts();

} // namespace AsrHelpers

#endif // ASRHELPERS_H
