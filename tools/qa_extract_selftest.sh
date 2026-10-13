#!/usr/bin/env bash
# ===== 提炼分块/画面采样 自测（离线）=====
# 用 awk 从 src/llm/qaagent.cpp 原样抽出 QaExtract / QaScan 的纯函数编译后跑用例。
# 背景：提炼曾是单请求 12000 字截断（1 小时以上丢后半段）且只认字幕文本——
# 分块与视觉扫帧改造的纯逻辑（分块/时间解析/合并去重/采样）在这里逐用例把关。
# 用法: bash tools/qa_extract_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/qaextracttest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/qa_extract_inline.h"
echo "==> 抽取 QaExtract / QaScan ..."
bash "$ROOT/tools/tests/gen_qa_extract.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I"$ROOT/src/subtitle" -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/qa_extract_selftest.cpp" -o "$WORK/qa_extract.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/qa_extract.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
