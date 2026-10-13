#!/usr/bin/env bash
# ===== 分段融合自测（离线）=====
# 编译真实 segmenter.cpp（纯函数，无 IO），只链 QtCore。
# 用法: bash tools/segmenter_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/segmentertest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

echo "==> 编译 segmenter 自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$ROOT/src/kb" -I"$ROOT/src/clip" -I"$ROOT/src/subtitle" -I"$ROOT/src/app" \
    "$ROOT/tools/tests/segmenter_selftest.cpp" "$ROOT/src/kb/segmenter.cpp" \
    -o "$WORK/segmenter_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/segmenter_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
