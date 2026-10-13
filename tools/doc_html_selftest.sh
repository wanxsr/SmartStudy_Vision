#!/usr/bin/env bash
# ===== Markdown 子集渲染器自测（离线）=====
# src/kb/mdrender.cpp 是纯函数文件（无 UI/Q_OBJECT 依赖），直接整文件编译进 harness
# ——测的就是源文件本体，无需抽取。
# 用法: bash tools/doc_html_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/dochtmltest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$ROOT/src/kb" \
    "$ROOT/tools/tests/doc_html_selftest.cpp" "$ROOT/src/kb/mdrender.cpp" \
    -o "$WORK/doc_html.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/doc_html.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
