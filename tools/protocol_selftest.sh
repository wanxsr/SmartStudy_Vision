#!/usr/bin/env bash
# ===== 协议解析自测（离线）=====
# 编译真实 protocollink.cpp（只测 parseJumpUrl，不碰注册表/不建监听），链 Qt6Network。
# 用法: bash tools/protocol_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/protocoltest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
MOC="$CLI_PATH/moc.exe"
mkdir -p "$WORK"

echo "==> moc 带 Q_OBJECT 的头 ..."
PATH="$CLI_PATH:$PATH" "$MOC" "$ROOT/src/app/logger.h" -o "$WORK/moc_logger.cpp" \
    -I"$ROOT/src/app" || { echo "[FATAL] moc 失败"; exit 1; }

echo "==> 编译 protocol 自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork \
    -I"$ROOT/src/app" \
    "$ROOT/tools/tests/protocol_selftest.cpp" "$ROOT/src/app/protocollink.cpp" \
    "$ROOT/src/app/logger.cpp" "$WORK/moc_logger.cpp" \
    -o "$WORK/protocol_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui -lQt6Network 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/protocol_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
