#!/usr/bin/env bash
# ===== AI 画质重制管线端到端探针（真实短视频过全管线）=====
# 覆盖：纯增强(NVENC)/增强+时域+去色带/超分x2/插帧60/全组合/范围裁剪/取消。
# 依赖 tools/opencv 与 tools/realesrgan、tools/rife（缺失对应用例自动判失败）。
# 用法: bash tools/remaster_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/remastertest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
OPENCV="$ROOT/tools/opencv"
mkdir -p "$WORK"

if [ ! -d "$OPENCV/x64/mingw/lib" ]; then
    echo "[跳过] 未找到 tools/opencv（先跑 bash tools/build_opencv.sh）"
    exit 0
fi

echo "==> 编译重制管线探针 ..."
MOC_OUT="$WORK/moc_remaster.cpp"
/c/Qt/6.8.3/mingw_64/bin/moc.exe "$ROOT/src/fx/remaster.h" -o "$MOC_OUT"
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O2 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtConcurrent \
    -I"$OPENCV/include" \
    -I"$ROOT/src/fx" -I"$ROOT/src/app" \
    "$ROOT/tools/tests/remaster_probe.cpp" \
    "$ROOT/src/fx/remaster.cpp" "$ROOT/src/fx/videoenhancer.cpp" \
    "$ROOT/src/fx/frameanalyzer.cpp" "$ROOT/src/fx/enhanceagent.cpp" \
    "$ROOT/src/app/mediautils.cpp" "$MOC_OUT" \
    -o "$WORK/remaster_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -L"$OPENCV/x64/mingw/lib" \
    -lQt6Core -lQt6Gui -lQt6Concurrent -lopencv_imgproc4100 -lopencv_core4100 \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -40 "$WORK/build.log"; exit 1
fi

echo "==> 跑端到端用例 ..."
PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$OPENCV/x64/mingw/bin:$PATH" \
    "$WORK/remaster_probe.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
