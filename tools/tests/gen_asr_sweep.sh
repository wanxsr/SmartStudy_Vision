#!/usr/bin/env bash
# ===== 从源码抽取 ASR 孤儿文件清扫函数，生成 harness 头文件 =====
# 供 tools/asr_sweep_selftest.sh 使用。抽取 src/subtitle/asrhelpers.cpp 里的真实实现
# （cleanupStaleTempArtifacts），Logger 在 harness 里以最小桩替代。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/subtitle/asrhelpers.cpp"
OUT="${1:?用法: gen_asr_sweep.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/subtitle/asrhelpers.cpp — do not edit'
    echo '#include <QDateTime>'
    echo '#include <QDir>'
    echo '#include <QFile>'
    echo '#include <QFileInfo>'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QStringLiteral>'
    echo ''
    echo '// —— 最小 Logger 桩：被抽函数只用到 instance().info ——'
    echo 'class Logger {'
    echo 'public:'
    echo '    static Logger &instance() { static Logger l; return l; }'
    echo '    void info(const QString &) {}'
    echo '    void warn(const QString &) {}'
    echo '};'
    echo ''
    extract_fn "$SRC" '^void cleanupStaleTempArtifacts'
} > "$OUT"
