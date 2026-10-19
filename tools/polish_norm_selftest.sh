#!/usr/bin/env bash
# ===== 格式规范化/去冗余自测（离线）=====
# 用 awk 从 src/subtitle/textpolisher.cpp 原样抽取 applyWidthNormalization /
# isFillerSpan / isFillerRemovalOnly 编译后跑用例。
# 重点：全角→半角归一化、口头冗余纯删除白名单（语气词/口癖/(然后)+/标点）、
# 删实词与替换拒绝。
# 用法: bash tools/polish_norm_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/polishnormtest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/polish_norm_inline.h"
echo "==> 抽取格式规范/去冗余函数 ..."
bash "$ROOT/tools/tests/gen_polish_norm.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/polish_norm_selftest.cpp" -o "$WORK/polish_norm.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/polish_norm.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
