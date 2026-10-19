#!/usr/bin/env bash
# ===== 下标/上标/分数识别自测（离线）=====
# 用 awk 从 src/subtitle/textpolisher.cpp 原样抽取换写/判定函数编译后跑用例。
# 重点：CO₂/x₁/½ 纯格式换写放行、读法在场的分数放行、口语分数确定性换写、
# 百分之不误伤、数字值变化仍被拦。
# 用法: bash tools/polish_math_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/polishmathtest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/polish_math_inline.h"
echo "==> 抽取下标/分数换写函数 ..."
bash "$ROOT/tools/tests/gen_polish_math.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/polish_math_selftest.cpp" -o "$WORK/polish_math.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/polish_math.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
