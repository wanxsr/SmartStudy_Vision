#!/usr/bin/env bash
# ===== 文献响应解析自测（离线）=====
# 用 awk 从 src/llm/literaturefinder.cpp 原样抽出 LitParse 组真实实现编译后跑用例。
# 覆盖：S2 search/match 两种响应、缺字段容忍、空壳行丢弃；arXiv Atom 的
# 标题/作者/年/pdf 直链/id 去版本号、多 entry、feed 头部跳过。
# 用法: bash tools/literature_parse_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/litparsetest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/literature_parse_inline.h"
echo "==> 抽取 LitParse 解析函数 ..."
bash "$ROOT/tools/tests/gen_literature_parse.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/literature_parse_selftest.cpp" -o "$WORK/lit_parse.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/lit_parse.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
