// ===== 媒体工具：ffmpeg 定位 / 缓存键 / 时间格式化。
//        原先这些基础件散落在 silence/subtitle/fx 各模块（findFfmpeg 曾住在
//        SilenceDetector 里，被 5 个模块反向依赖），现集中到这里成为公共层。
#ifndef MEDIAUTILS_H
#define MEDIAUTILS_H

#include <QString>

namespace MediaUtils {

// 定位本机 ffmpeg：环境变量 FFMPEG_BIN → PATH → exe 旁候选 → 常见安装位置。
// 找不到返回空串（调用方按"无法处理"给出明确提示）。
QString findFfmpeg();

// 媒体缓存键：绝对路径|大小|mtime（|extraSalt）的 MD5 前 16 位。
// 文件被改动/重新导出后键自动变化，旧缓存天然失效。各缓存（音频/降噪副本）共用；
// extraSalt 供把配置指纹（如降噪算法/强度/模型）拼进键——配置一变键即变、旧缓存自动作废。
QString cacheKey(const QString &mediaPath, const QString &extraSalt = QString());

// 毫秒 → "HH:MM:SS"（负值按 0 处理）。进度条/断点/静音/字幕编辑统一显示口径。
QString formatHms(qint64 ms);

} // namespace MediaUtils

#endif // MEDIAUTILS_H
