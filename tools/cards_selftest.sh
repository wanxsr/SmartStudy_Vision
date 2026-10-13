#!/usr/bin/env bash
# ===== 卡片解析自测（离线）=====
# 编译真实 cardgenerator.cpp + cardstore + segmenter + llmutils（不发网络请求），
# AppSettings 用桩（测试文件内定义），Key 假值走纯解析路径。
# 用法: bash tools/cards_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/cardstest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
MOC="$CLI_PATH/moc.exe"
mkdir -p "$WORK"

echo "==> moc 带 Q_OBJECT 的头 ..."
for H in "$ROOT/src/app/logger.h" "$ROOT/src/kb/cardstore.h" "$ROOT/src/app/historystore.h" \
         "$ROOT/src/llm/cardgenerator.h"; do
    NAME="$(basename "$H" .h)"
    PATH="$CLI_PATH:$PATH" "$MOC" "$H" -o "$WORK/moc_$NAME.cpp" \
        -I"$ROOT/src/app" -I"$ROOT/src/kb" -I"$ROOT/src/subtitle" -I"$ROOT/src/llm" \
        || { echo "[FATAL] moc 失败: $H"; exit 1; }
done

echo "==> 编译 cards 解析自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I/c/Qt/6.8.3/mingw_64/include/QtNetwork -I/c/Qt/6.8.3/mingw_64/include/QtWidgets \
    -I"$ROOT/src/kb" -I"$ROOT/src/app" -I"$ROOT/src/subtitle" -I"$ROOT/src/llm" -I"$ROOT/src/clip" \
    -I"$ROOT/src/fx" \
    "$ROOT/tools/tests/cards_selftest.cpp" "$ROOT/src/llm/cardgenerator.cpp" \
    "$ROOT/src/llm/llmutils.cpp" "$ROOT/src/kb/cardstore.cpp" "$ROOT/src/kb/segmenter.cpp" \
    "$ROOT/src/app/historystore.cpp" "$ROOT/src/app/logger.cpp" \
    "$WORK"/moc_*.cpp \
    -o "$WORK/cards_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui -lQt6Sql -lQt6Network 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -40 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/cards_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
