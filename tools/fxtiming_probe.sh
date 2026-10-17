#!/usr/bin/env bash
# ===== 滤镜链分段时间探针（1920×1080 每帧耗时：四段单测 + 全开）=====
# 为"1080p 全开 ≤40ms 实时线"重构提供前后对比基准。链真实 videoenhancer.cpp + OpenCV。
# 依赖 tools/opencv/（bash tools/build_opencv.sh 产出）。
# 用法: bash tools/fxtiming_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/fxtiming"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
OPENCV="$ROOT/tools/opencv"
mkdir -p "$WORK"

if [ ! -d "$OPENCV/x64/mingw/lib" ]; then
    echo "[跳过] 未找到 tools/opencv（先跑 bash tools/build_opencv.sh）"
    exit 0
fi

echo "==> 编译滤镜链计时探针 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O2 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$OPENCV/include" \
    -I"$ROOT/src/fx" \
    "$ROOT/tools/tests/fxtiming_probe.cpp" "$ROOT/src/fx/videoenhancer.cpp" \
    -o "$WORK/fxtiming_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -L"$OPENCV/x64/mingw/lib" \
    -lQt6Core -lQt6Gui -lopencv_imgproc4100 -lopencv_core4100 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 计时（1920×1080 × 60 帧/项）..."
PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$OPENCV/x64/mingw/bin:$PATH" "$WORK/fxtiming_probe.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
