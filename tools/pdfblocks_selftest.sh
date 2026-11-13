#!/usr/bin/env bash
# ===== page_blocks 落库自测（离线，隔离 org/app）=====
# 链接真实 pdfdocstore.cpp + historystore.cpp + logger.obj（同 subtitlecache_selftest 配方），
# 验证 DDL/回环/三处级联/scan_empty/指纹过期。用法: bash tools/pdfblocks_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/pdfblockstest"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
BUILDDIR="$ROOT/build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug"
LOGOBJ=$(ls "$BUILDDIR"/CMakeFiles/ZhiYing.dir/src/app/logger.cpp.obj 2>/dev/null | head -1)
mkdir -p "$WORK"

[ -f "$LOGOBJ" ] || { echo "[FATAL] 找不到 logger.cpp.obj，请先构建 Debug：$BUILDDIR"; exit 1; }

echo "==> 生成 moc（只对涉及的三个 Q_OBJECT 头，避免拖入整目标 moc 闭包）..."
MOC=/c/Qt/6.8.3/mingw_64/bin/moc.exe
"$MOC" "$ROOT/src/pdf/pdfdocstore.h" -o "$WORK/moc_pdfdocstore.cpp" || exit 1
"$MOC" "$ROOT/src/app/historystore.h" -o "$WORK/moc_historystore.cpp" || exit 1
"$MOC" "$ROOT/src/app/logger.h" -o "$WORK/moc_logger.cpp" || exit 1

echo "==> 编译 page_blocks 自测..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -DUNICODE -D_UNICODE -DQT_CORE_LIB -DQT_SQL_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I"$ROOT/src/pdf" -I"$ROOT/src/app" \
    "$ROOT/tools/tests/pdfblocks_selftest.cpp" \
    "$ROOT/src/pdf/pdfdocstore.cpp" \
    "$ROOT/src/app/historystore.cpp" \
    "$WORK/moc_pdfdocstore.cpp" "$WORK/moc_historystore.cpp" "$WORK/moc_logger.cpp" \
    "$LOGOBJ" -o "$WORK/pdfblocks_test.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Sql -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI:$PATH" "$WORK/pdfblocks_test.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
