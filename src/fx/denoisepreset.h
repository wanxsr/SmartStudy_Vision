// ===== 音频降噪链统一构造：播放副本与导出共用同一份滤镜串，保证听感一致 =====
// 三段式：highpass/lowpass 带宽前置（切掉人声频段外的隆隆声/嘶嘶声）+ 主降噪。
// 算法两档：标准 afftdn（稳态噪声，音乐类视频适用，零模型）
//          AI arnndn（RNN 语音降噪，键盘声/点击声等非稳态噪声质变，需 rnnoise 模型，缺失自动回退）
// 强度三档：轻 / 中 / 强（映射 afftdn 参数组或 arnndn 干湿比）
#ifndef DENOISEPRESET_H
#define DENOISEPRESET_H

#include <QString>

namespace DenoisePreset {

enum class Mode { Standard, Ai };
enum class Strength { Light, Medium, Strong };

// 从设置读取当前档位（键 denoise/mode = standard|ai，denoise/strength = light|medium|strong）
Mode currentMode();
Strength currentStrength();

// 定位 rnnoise 模型（.rnnn）：设置路径 → exe 旁 tools/rnnoise → 开发目录 tools/rnnoise。
// 找不到返回空串（调用方回退标准档）。
QString locateRnnoiseModel();

// 构造降噪滤镜链（不含 -af 前缀）。AI 档模型缺失时自动回退标准档并记日志。
QString buildDenoiseChain();

// 降噪副本缓存路径（键 = 路径+大小+mtime + 配置指纹（算法|强度|模型）；
// 源文件变化或降噪设置变化都自动失效）。播放器与生成任务共用同一份键规则。
QString denoisedCachePath(const QString &logicalPath);

} // namespace DenoisePreset

#endif // DENOISEPRESET_H
