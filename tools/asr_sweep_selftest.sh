#!/usr/bin/env bash
# ===== ASR 孤儿文件清扫自测（离线）=====
# 用 awk 从 src/subtitle/asrhelpers.cpp 原样抽出 cleanupStaleTempArtifacts 编译后跑用例
# （Logger 以最小桩替代）。在真实系统临时目录验证：只清超龄孤儿、不动新鲜文件。
# 用法: bash tools/asr_sweep_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/asrsweeptest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/asr_sweep_inline.h"
echo "==> 抽取清扫函数 ..."
bash "$ROOT/tools/tests/gen_asr_sweep.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/asr_sweep_selftest.cpp" -o "$WORK/asr_sweep.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/asr_sweep.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
