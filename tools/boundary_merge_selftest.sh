#!/usr/bin/env bash
# ===== 窗口边界劈句合并自测（离线）=====
# 直接编译包含真实 src/subtitle/subtitletypes.h（header-only mergeBoundaryCues）。
# 重点：跨界句去重——时间衔接 + ≥2 字后缀/前缀重叠双判定，宁不合并不误并。
# 用法: bash tools/boundary_merge_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/boundarymergetest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    "$ROOT/tools/tests/boundary_merge_selftest.cpp" -o "$WORK/boundary_merge.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/boundary_merge.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
