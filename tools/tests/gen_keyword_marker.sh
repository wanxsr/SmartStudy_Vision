#!/usr/bin/env bash
# ===== 从源码抽取字幕关键词着色函数，生成 harness 头文件 =====
# 供 tools/keyword_marker_selftest.sh 使用。抽取的是 src/player/videoPlayerWidget.cpp
# 匿名空间里的真实实现（markKeywords），不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/player/videoPlayerWidget.cpp"
OUT="${1:?用法: gen_keyword_marker.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/player/videoPlayerWidget.cpp — do not edit'
    echo '#include <QColor>'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QVector>'
    echo '#include <algorithm>'
    echo ''
    extract_fn "$SRC" '^inline QString markKeywords'
} > "$OUT"
