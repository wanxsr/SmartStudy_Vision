#!/usr/bin/env bash
# ===== 断点检测数量控制自测（离线）=====
# 直接编译 src/clip/clipdetector.cpp 的真实实现（非抽取，含 SceneChangeDetector 也无妨）。
# 重点：本地「检测断点」不再切出几十个断点——关键词同话题合并、段落最短小节与上限。
# 用法: bash tools/clipdetector_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/clipdettest"
QT_ROOT="${QT_ROOT:-/c/Qt/6.8.3/mingw_64}"   # Qt 安装根目录可经环境变量覆盖
QT_BIN="$QT_ROOT/bin"
mkdir -p "$WORK"

echo "==> 编译 clipdetector 自测 ..."
if ! PATH="$QT_BIN:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I"$QT_ROOT/include" -I"$QT_ROOT/include/QtCore" \
    -I"$QT_ROOT/include/QtGui" \
    -I"$ROOT/src/clip" -I"$ROOT/src/subtitle" -I"$ROOT/src/app" \
    "$ROOT/tools/tests/clipdetector_selftest.cpp" "$ROOT/src/clip/clipdetector.cpp" \
    "$ROOT/src/app/mediautils.cpp" \
    -o "$WORK/clipdetector_selftest.exe" \
    -L"$QT_ROOT/lib" -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$QT_BIN:$PATH" "$WORK/clipdetector_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
