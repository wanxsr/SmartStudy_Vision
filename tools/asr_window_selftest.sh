#!/usr/bin/env bash
# ===== 实时字幕覆盖区间工具自测（离线）=====
# 用 awk 从 src/subtitle/livesubtitlecontroller.cpp 原样抽出
# coveredStartAfter / nextUncovered / windowLenMs 编译后跑用例。
# 重点：断点续识别的补洞定位与窗口夹紧——补洞窗口绝不越界碾过已覆盖区间
#（否则 mergeIntoStore 的窗口删除会把用户已编辑的字幕替换成重识别结果）。
# 用法: bash tools/asr_window_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/asrwindowtest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/asr_window_inline.h"
echo "==> 抽取覆盖区间工具函数 ..."
bash "$ROOT/tools/tests/gen_asr_window.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/asr_window_selftest.cpp" -o "$WORK/asr_window.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/asr_window.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
