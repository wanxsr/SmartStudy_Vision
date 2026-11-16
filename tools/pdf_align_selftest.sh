#!/usr/bin/env bash
# ===== PDF 对齐/页锚点自测（离线）=====
# 用 awk 从 src/pdf/pdfaligner.cpp 与 src/llm/llmutils.cpp 原样抽出真实实现编译后跑用例。
# 覆盖：切词、词边界命中计数、页匹配打分、时刻区间合并、[页 N] 链接化。
# 用法: bash tools/pdf_align_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/pdfaligntest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/pdf_align_inline.h"
echo "==> 抽取 PdfAlign/linkifyPageRefs ..."
bash "$ROOT/tools/tests/gen_pdf_align.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/pdf_align_selftest.cpp" -o "$WORK/pdf_align.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/pdf_align.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
