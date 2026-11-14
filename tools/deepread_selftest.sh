#!/usr/bin/env bash
# ===== 深读引擎核心自测（离线）=====
# 直接编译 src/agent/deepreadcore.h（与主程序共享实现）。用法: bash tools/deepread_selftest.sh [--keep]
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/deepreadtest"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
mkdir -p "$WORK"

if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/src/agent" \
    "$ROOT/tools/tests/deepread_selftest.cpp" -o "$WORK/deepread_test.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -20 "$WORK/build.log"; exit 1
fi

PATH="$CLI:$PATH" "$WORK/deepread_test.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
