#!/usr/bin/env bash
# ===== 字幕关键词着色自测（离线）=====
# 用 awk 从 src/player/videoPlayerWidget.cpp 原样抽出 markKeywords 编译后跑用例。
# 重点：只给关键词本身着色（不是整句），重叠/重复/大小写/HTML 转义都不能错位。
# 用法: bash tools/keyword_marker_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/kwmarkertest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/keyword_marker_inline.h"
echo "==> 抽取 markKeywords ..."
bash "$ROOT/tools/tests/gen_keyword_marker.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/keyword_marker_selftest.cpp" -o "$WORK/keyword_marker.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/keyword_marker.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
