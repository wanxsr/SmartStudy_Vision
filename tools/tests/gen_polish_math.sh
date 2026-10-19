#!/usr/bin/env bash
# ===== 从源码抽取下标/分数识别函数，生成 harness 头文件 =====
# 供 tools/polish_math_selftest.sh 使用。抽取 src/subtitle/textpolisher.cpp
# 匿名空间里的真实实现（scriptDigit/isPureScriptSwap/isFractionConversion/
# parseSmallNum/fractionGlyph/applySpokenFractions），按依赖序排列。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/subtitle/textpolisher.cpp"
OUT="${1:?用法: gen_polish_math.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/subtitle/textpolisher.cpp — do not edit'
    echo '#include <QChar>'
    echo '#include <QRegularExpression>'
    echo '#include <QString>'
    echo ''
    extract_fn "$SRC" "^static bool isCjkNumeral"
    echo ""
    extract_fn "$SRC" "^static QChar scriptDigit"
    echo ''
    extract_fn "$SRC" '^static bool isPureScriptSwap'
    echo ''
    extract_fn "$SRC" '^static bool isFractionConversion'
    echo ''
    extract_fn "$SRC" '^static int parseSmallNum'
    echo ''
    extract_fn "$SRC" '^static QString fractionGlyph'
    echo ''
    extract_fn "$SRC" "^static QString applySpokenFractions"
    echo ""
    extract_fn "$SRC" "^static QString applySpokenDegrees"
    echo ""
    extract_fn "$SRC" "^static QString applySpokenScripts"
} > "$OUT"
