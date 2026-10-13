#!/usr/bin/env bash
# ===== 自测题/关键画面 解析自测（离线）=====
# 用 awk 从 src/llm/{quizgenerator,keyframepicker}.cpp 原样抽出解析纯函数编译后跑用例。
# 用法: bash tools/doc_parsers_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/docparserstest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/doc_parsers_inline.h"
echo "==> 抽取解析纯函数 ..."
bash "$ROOT/tools/tests/gen_doc_parsers.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/src/kb" -I"$ROOT/src/llm" -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/doc_parsers_selftest.cpp" -o "$WORK/doc_parsers.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/doc_parsers.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
