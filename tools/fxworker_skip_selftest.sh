#!/usr/bin/env bash
# ===== 滤镜工作线程静态跳帧自测 =====
# 断言：静止 30 帧后处理链停摆/门关闭恢复/版本重置/重新积累。
# 依赖 tools/opencv/（bash tools/build_opencv.sh 产出）。
# 用法: bash tools/fxworker_skip_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/fxworkertest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
OPENCV="$ROOT/tools/opencv"
mkdir -p "$WORK"

if [ ! -d "$OPENCV/x64/mingw/lib" ]; then
    echo "[跳过] 未找到 tools/opencv（先跑 bash tools/build_opencv.sh）"
    exit 0
fi

echo "==> 编译 worker 跳帧自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O2 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$OPENCV/include" \
    -I"$ROOT/src/fx" \
    "$ROOT/tools/tests/fxworker_skip_selftest.cpp" \
    "$ROOT/src/fx/videofxworker.cpp" "$ROOT/src/fx/videoenhancer.cpp" \
    -o "$WORK/fxworker_skip_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -L"$OPENCV/x64/mingw/lib" \
    -lQt6Core -lQt6Gui -lopencv_imgproc4100 -lopencv_core4100 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$OPENCV/x64/mingw/bin:$PATH" \
    "$WORK/fxworker_skip_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
