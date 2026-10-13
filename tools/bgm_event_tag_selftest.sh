#!/usr/bin/env bash
# ===== BGM 事件门判定自测（离线）=====
# 用 awk 从 src/subtitle/sensevoiceengine.cpp 原样抽出 isBgmEventTag 编译后跑用例。
# 重点：只有整窗被模型标为 <|BGM|> 才丢弃；Sing/语音/其他事件一律不拦，
# 旧版导出无 event 字段时行为不变。
# 用法: bash tools/bgm_event_tag_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/bgmselftest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/bgm_event_tag_inline.h"
echo "==> 抽取 isBgmEventTag ..."
bash "$ROOT/tools/tests/gen_bgm_event_tag.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/bgm_event_tag_selftest.cpp" -o "$WORK/bgm_event_tag.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/bgm_event_tag.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
