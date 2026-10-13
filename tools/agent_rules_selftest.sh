#!/usr/bin/env bash
# ===== AI 助手意图引擎自测（离线）=====
# 用 awk 从 src/agent/knowledgeagent.cpp 原样抽出 离线规则/时间解析/JSON解析 编译后跑用例。
# 校验的是 src 里那份真实实现（见 tools/tests/gen_agent_rules.sh），不是另抄的拷贝。
# 用法: bash tools/agent_rules_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/agentrulestest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/agent_rules_inline.h"
echo "==> 抽取意图引擎纯函数 ..."
bash "$ROOT/tools/tests/gen_agent_rules.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/src/agent" -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/agent_rules_selftest.cpp" -o "$WORK/agent_rules.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/agent_rules.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
