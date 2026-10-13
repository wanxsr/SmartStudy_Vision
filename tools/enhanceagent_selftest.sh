#!/usr/bin/env bash
# ===== 画质 Agent 自测（离线，链真实 frameanalyzer/enhanceagent/videoenhancer + OpenCV）=====
# 断言：分析器方向性、决策方向、约束钳制/过曝保护/速率限制、状态机锁定/心跳解锁/
# 场景重置/最少评估帧数、重点片段激进参数、手动干预钉住、toFfmpegChain。
# 依赖 tools/opencv/（bash tools/build_opencv.sh 产出）。
# 用法: bash tools/enhanceagent_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/enhanceagenttest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
OPENCV="$ROOT/tools/opencv"
mkdir -p "$WORK"

if [ ! -d "$OPENCV/x64/mingw/lib" ]; then
    echo "[跳过] 未找到 tools/opencv（先跑 bash tools/build_opencv.sh）"
    exit 0
fi

echo "==> 编译画质 Agent 自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O2 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$OPENCV/include" \
    -I"$ROOT/src/fx" \
    "$ROOT/tools/tests/enhanceagent_selftest.cpp" \
    "$ROOT/src/fx/videoenhancer.cpp" "$ROOT/src/fx/frameanalyzer.cpp" \
    "$ROOT/src/fx/enhanceagent.cpp" \
    -o "$WORK/enhanceagent_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -L"$OPENCV/x64/mingw/lib" \
    -lQt6Core -lQt6Gui -lopencv_imgproc4100 -lopencv_core4100 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$OPENCV/x64/mingw/bin:$PATH" "$WORK/enhanceagent_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
