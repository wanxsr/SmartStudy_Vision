#!/usr/bin/env bash
# ===== 降噪副本缓存键指纹自测（离线）=====
# 用 awk 从 src/fx/denoisepreset.cpp / src/app/mediautils.cpp 原样抽出
# denoisedCachePath 与 cacheKey 编译后跑用例（档位由测试桩切换）。
# 重点：降噪算法/强度/模型任一变化 → 缓存键必变（修"改设置永远用旧副本"的 bug）。
# 用法: bash tools/denoise_key_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/denoisekeytest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

HEADER="$ROOT/tools/tests/denoise_key_inline.h"
echo "==> 抽取 denoisedCachePath / cacheKey ..."
bash "$ROOT/tools/tests/gen_denoise_key.sh" "$HEADER" || exit 1

if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -fpermissive \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/denoise_key_selftest.cpp" -o "$WORK/denoise_key.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/denoise_key.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
