#!/usr/bin/env bash
# ===== 内容总结流式（SSE）解析自测（离线，不联网）=====
# 用 awk 从 src/llm/llmutils.cpp 原样抽出 parseSseFrame / drainSseFrames 编译后跑用例。
# 重点：网络分包会把一帧从任意字节处截断，逐字节喂与一次喂完必须得到相同正文。
# 真实 SSE 往返另见 tools/sse_livecheck.sh。
# 用法: bash tools/sse_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/sseselftest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/sse_parsers_inline.h"
echo "==> 抽取 SSE 解析函数 ..."
bash "$ROOT/tools/tests/gen_sse_parser.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/sse_parsecheck_main.cpp" -o "$WORK/sse_parsecheck.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/sse_parsecheck.exe"
rc=$?
[ "$rc" = 0 ] && echo "  全部通过" || echo "  有用例失败（退出码 $rc）"

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
