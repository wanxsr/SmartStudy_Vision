#!/usr/bin/env bash
# ===== 从源码抽取降噪副本缓存键函数，生成 harness 头文件 =====
# 供 tools/denoise_key_selftest.sh 使用。抽取的是真实实现（不是另抄的拷贝）：
#   - src/fx/denoisepreset.cpp 的 DenoisePreset::denoisedCachePath（配置指纹进键）
#   - src/app/mediautils.cpp 的 MediaUtils::cacheKey（extraSalt 附加段）
# 依赖的设置读取函数（currentMode/currentStrength/locateRnnoiseModel）由测试桩提供，
# 便于用例里切换档位模拟"用户改设置"。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${1:?用法: gen_denoise_key.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/fx/denoisepreset.cpp + src/app/mediautils.cpp — do not edit'
    echo '#include <QDir>'
    echo '#include <QFileInfo>'
    echo '#include <QCryptographicHash>'
    echo '#include <QString>'
    echo '#include <QStringLiteral>'
    echo ''
    echo '// ---- 测试桩：替代 settingsdialog.cpp 里读 QSettings 的实现 ----'
    echo 'namespace DenoisePreset {'
    echo 'enum class Mode { Standard, Ai };'
    echo 'enum class Strength { Light, Medium, Strong };'
    echo 'inline Mode g_mode = Mode::Ai;'
    echo 'inline Strength g_strength = Strength::Medium;'
    echo 'inline QString g_model; // 空=模型缺失'
    echo 'inline Mode currentMode() { return g_mode; }'
    echo 'inline Strength currentStrength() { return g_strength; }'
    echo 'inline QString locateRnnoiseModel() { return g_model; }'
    echo '} // namespace DenoisePreset'
    echo ''
    echo '// ---- 抽取：MediaUtils::cacheKey（真实实现） ----'
    echo 'namespace MediaUtils {'
    extract_fn "$ROOT/src/app/mediautils.cpp" '^QString cacheKey'
    echo '} // namespace MediaUtils'
    echo ''
    echo '// ---- 抽取：DenoisePreset::denoisedCachePath（真实实现） ----'
    echo 'namespace DenoisePreset {'
    extract_fn "$ROOT/src/fx/denoisepreset.cpp" '^QString denoisedCachePath'
    echo '} // namespace DenoisePreset'
} > "$OUT"
