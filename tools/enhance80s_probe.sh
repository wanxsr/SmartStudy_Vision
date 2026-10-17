#!/usr/bin/env bash
# ===== 真实视频画质 Agent 探针 =====
# 给定任意视频，抽 4 个 12s 场景（实验/暗场/标题卡/公式卡，默认按本片时间轴），
# 用真实 EnhanceAgent 整段跑一遍，输出状态流转+锁定参数+前后对比图到指定目录。
# 用法: bash tools/enhance80s_probe.sh <video> <out_dir> [场景 "名字 时刻s" ...]
#   默认场景针对「80年代 简易化学实验室」：s1_hands=120 s2_flame=237 s3_bluecard=774 s4_lab=1074
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
OPENCV="$ROOT/tools/opencv"
VIDEO="${1:?用法: enhance80s_probe.sh <video> <out_dir>}"
OUT="${2:?用法: enhance80s_probe.sh <video> <out_dir>}"
shift 2
SCENES=("$@")
[ ${#SCENES[@]} -eq 0 ] && SCENES=("s1_hands 120" "s2_flame 237" "s3_bluecard 774" "s4_lab 1074")

WORK="$ROOT/build/enhance80s"
FRAMES="$WORK/frames"
mkdir -p "$FRAMES" "$OUT"

if [ ! -d "$OPENCV/x64/mingw/lib" ]; then
    echo "[跳过] 未找到 tools/opencv（先跑 bash tools/build_opencv.sh）"
    exit 0
fi

for sc in "${SCENES[@]}"; do
    name=${sc% *}; t=${sc#* }
    mkdir -p "$FRAMES/$name"
    echo "==> 抽帧 $name @$t (12s)"
    ffmpeg -y -hide_banner -loglevel error -ss "$t" -i "$VIDEO" -t 12 -vf fps=25 \
        "$FRAMES/$name/f_%04d.png"
done

echo "==> 编译探针 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O2 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$OPENCV/include" \
    -I"$ROOT/src/fx" \
    "$ROOT/tools/tests/enhance80s_probe.cpp" \
    "$ROOT/src/fx/videoenhancer.cpp" "$ROOT/src/fx/frameanalyzer.cpp" \
    "$ROOT/src/fx/enhanceagent.cpp" \
    -o "$WORK/enhance80s_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -L"$OPENCV/x64/mingw/lib" \
    -lQt6Core -lQt6Gui -lopencv_imgproc4100 -lopencv_core4100 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑探针 ..."
PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$OPENCV/x64/mingw/bin:$PATH" \
    "$WORK/enhance80s_probe.exe" "$FRAMES" "$OUT"
