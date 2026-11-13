#!/usr/bin/env bash
# ===== 字幕译文（双语）存储自测（离线，隔离 org/app）=====
# 链接真实 subtitlestore.cpp + subtitlecache.cpp + historystore.cpp + logger.obj + 定向 moc
# 用法: bash tools/subtitle_tr_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/subtitletrtest"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
BUILDDIR="$ROOT/build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug"
LOGOBJ=$(ls "$BUILDDIR"/CMakeFiles/ZhiYing.dir/src/app/logger.cpp.obj 2>/dev/null | head -1)
mkdir -p "$WORK"

[ -f "$LOGOBJ" ] || { echo "[FATAL] 找不到 logger.cpp.obj，请先构建 Debug：$BUILDDIR"; exit 1; }

echo "==> 生成 moc（只对涉及的 Q_OBJECT 头）..."
MOC=/c/Qt/6.8.3/mingw_64/bin/moc.exe
"$MOC" "$ROOT/src/subtitle/subtitlestore.h" -o "$WORK/moc_subtitlestore.cpp" || exit 1
"$MOC" "$ROOT/src/app/historystore.h" -o "$WORK/moc_historystore.cpp" || exit 1
"$MOC" "$ROOT/src/app/logger.h" -o "$WORK/moc_logger.cpp" || exit 1

echo "==> 编译双语存储自测..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -DUNICODE -D_UNICODE -DQT_CORE_LIB -DQT_SQL_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I"$ROOT/src/subtitle" -I"$ROOT/src/app" \
    "$ROOT/tools/tests/subtitle_tr_selftest.cpp" \
    "$ROOT/src/subtitle/subtitlestore.cpp" \
    "$ROOT/src/subtitle/subtitlecache.cpp" \
    "$ROOT/src/app/historystore.cpp" \
    "$WORK/moc_subtitlestore.cpp" "$WORK/moc_historystore.cpp" "$WORK/moc_logger.cpp" \
    "$LOGOBJ" -o "$WORK/subtitle_tr_test.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Sql -lQt6Gui -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI:$PATH" "$WORK/subtitle_tr_test.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
