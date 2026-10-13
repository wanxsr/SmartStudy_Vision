#!/usr/bin/env bash
# ===== 导出滤镜转义自测（离线）=====
# 用 awk 从 src/export/exportdialog.cpp 原样抽出 escapeFilterPath /
# escapeFilterPathQuoted 编译后跑用例，固化"盘符冒号双层 vs 引号内单层转义"
# 的实测结论（此前烧录字幕导出必失败的根因）。
# 用法: bash tools/export_escape_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/exportescapetest"
QT_ROOT="${QT_ROOT:-/c/Qt/6.8.3/mingw_64}"   # Qt 安装根目录可经环境变量覆盖
QT_BIN="$QT_ROOT/bin"
MINGW_BIN="${MINGW_BIN:-/c/Qt/Tools/mingw1310_64/bin}"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/export_escape_inline.h"
echo "==> 抽取 escapeFilterPath / escapeFilterPathQuoted ..."
bash "$ROOT/tools/tests/gen_export_escape.sh" "$HEADER" || exit 1

if ! PATH="$QT_BIN:$MINGW_BIN:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I"$QT_ROOT/include" -I"$QT_ROOT/include/QtCore" \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/export_escape_selftest.cpp" -o "$WORK/export_escape.exe" \
    -L"$QT_ROOT/lib" -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$QT_BIN:$PATH" "$WORK/export_escape.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
