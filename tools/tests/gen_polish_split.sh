#!/usr/bin/env bash
# ===== 从源码抽取字幕分句/去标点函数，生成 harness 头文件 =====
# 供 tools/polish_split_selftest.sh 使用。抽取 src/subtitle/textpolisher.cpp
# 匿名空间里的真实实现（visibleLength/stripSentencePunct/splitAtPunctuation/
# splitAtConjunction/splitCueForDisplay），按依赖序排列。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/subtitle/textpolisher.cpp"
OUT="${1:?用法: gen_polish_split.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/subtitle/textpolisher.cpp — do not edit'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QVector>'
    echo '#include <QRegularExpression>'
    echo ''
    echo '#include "../../src/subtitle/subtitletypes.h"'
    echo ''
    echo 'constexpr int kMaxCueChars = 16;'
    echo ''
    extract_fn "$SRC" '^static QString collapseDotRuns'
    echo ''
    extract_fn "$SRC" '^static int visibleLength'
    echo ''
    extract_fn "$SRC" '^static QString stripSentencePunct'
    echo ''
    extract_fn "$SRC" '^static QString stripSentencePunctAll'
    echo ''
    extract_fn "$SRC" '^static QStringList splitAtPunctuation'
    echo ''
    extract_fn "$SRC" '^static QStringList splitAtConjunction'
    echo ''
    extract_fn "$SRC" '^static QVector<Subtitle::Cue> splitCueForDisplay'
} > "$OUT"
