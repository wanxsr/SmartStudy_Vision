#!/usr/bin/env bash
# ===== ASR 切条自测（离线）=====
# 用 awk 从 src/subtitle/sensevoiceengine.cpp 原样抽出 TokenItem + tokensToCues
# 编译后跑用例。重点：≤2 字碎条（x一/y一 因停顿单独成条）并回前条不单起一行。
# 用法: bash tools/asr_tokens_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/asrtokentest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/asr_tokens_inline.h"
echo "==> 抽取切条函数 ..."
bash "$ROOT/tools/tests/gen_asr_tokens.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/asr_tokens_selftest.cpp" -o "$WORK/asr_tokens.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/asr_tokens.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
