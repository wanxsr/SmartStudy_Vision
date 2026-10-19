#!/usr/bin/env bash
# ===== 从源码抽取格式规范/去冗余函数，生成 harness 头文件 =====
# 供 tools/polish_norm_selftest.sh 使用。抽取 src/subtitle/textpolisher.cpp
# 匿名空间里的真实实现（applyWidthNormalization/isFillerSpan/isFillerRemovalOnly）。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/subtitle/textpolisher.cpp"
OUT="${1:?用法: gen_polish_norm.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/subtitle/textpolisher.cpp — do not edit'
    echo '#include <QChar>'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo ''
    extract_fn "$SRC" '^static QString applyWidthNormalization'
    echo ''
    extract_fn "$SRC" '^static bool isFillerSpan'
    echo ''
    extract_fn "$SRC" '^static bool isFillerRemovalOnly'
} > "$OUT"
