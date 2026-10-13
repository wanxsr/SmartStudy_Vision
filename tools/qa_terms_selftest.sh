#!/usr/bin/env bash
# ===== 答疑检索切词自测（离线）=====
# 用 awk 从 src/llm/qaagent.cpp 原样抽出 QaTerms::splitTerms 编译后跑用例。
# 重点：中文问句要能切成可词面命中的内容词（旧实现整句当一个词，命中恒失败）。
# 用法: bash tools/qa_terms_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/qatermstest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/qa_terms_inline.h"
echo "==> 抽取 QaTerms::splitTerms ..."
bash "$ROOT/tools/tests/gen_qa_terms.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/qa_terms_selftest.cpp" -o "$WORK/qa_terms.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/qa_terms.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
