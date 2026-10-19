#!/usr/bin/env bash
# ===== 字幕分句/去标点自测（离线）=====
# 用 awk 从 src/subtitle/textpolisher.cpp 原样抽出分句/去标点函数编译后跑用例。
# 重点：标点只用于定位切分点、切完即弃——字幕文本不出现句读标点；
# 3.14/12:30 等内部字符不受影响；纯标点文本回退。
# 用法: bash tools/polish_split_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/polishsplittest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/polish_split_inline.h"
echo "==> 抽取分句/去标点函数 ..."
bash "$ROOT/tools/tests/gen_polish_split.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/polish_split_selftest.cpp" -o "$WORK/polish_split.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/polish_split.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
