#!/usr/bin/env bash
# ===== 知识点抽取解析自测（离线，不联网）=====
# 用 awk 从 src/llm/knowledgeextractor.cpp 原样抽出解析函数，配替身类型编译后跑用例。
# 校验三段链路：取时间戳 → 材料行编号 → 「行号. 知识点 | 别名」回解成 KnowledgePoint。
# 依据: 与 tools/llm_selftest.sh 同一套“从源码抽取真实函数”的做法。
# 真实 API 往返另见 tools/knowledge_livecheck.sh。
# 用法: bash tools/knowledge_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/knowledgeselftest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/knowledge_parsers_inline.h"
echo "==> 抽取解析函数 ..."
bash "$ROOT/tools/tests/gen_knowledge_parsers.sh" "$HEADER" || exit 1

PASS=0; FAIL=0
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/knowledge_parsecheck_main.cpp" -o "$WORK/knowledge_parsecheck.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/knowledge_parsecheck.exe"
rc=$?
[ "$rc" = 0 ] && echo "  全部通过" || echo "  有用例失败（退出码 $rc）"

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
