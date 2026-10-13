#!/usr/bin/env bash
# ===== 知识卡片库自测（离线）=====
# 编译真实 CardStore + HistoryStore（DB 后端）+ 真实 Logger（moc 生成），
# 用独立 org/app 隔离，不碰真实 history.db。
# 用法: bash tools/cardstore_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/cardstoretest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
MOC="$CLI_PATH/moc.exe"
mkdir -p "$WORK"

echo "==> moc 带 Q_OBJECT 的头 ..."
for H in "$ROOT/src/app/logger.h" "$ROOT/src/kb/cardstore.h" "$ROOT/src/app/historystore.h"; do
    NAME="$(basename "$H" .h)"
    PATH="$CLI_PATH:$PATH" "$MOC" "$H" -o "$WORK/moc_$NAME.cpp" \
        -I"$ROOT/src/app" -I"$ROOT/src/kb" -I"$ROOT/src/subtitle" \
        || { echo "[FATAL] moc 失败: $H"; exit 1; }
done

echo "==> 编译 cardstore 自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I"$ROOT/src/kb" -I"$ROOT/src/app" -I"$ROOT/src/subtitle" \
    "$ROOT/tools/tests/cardstore_selftest.cpp" "$ROOT/src/kb/cardstore.cpp" \
    "$ROOT/src/app/historystore.cpp" "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_logger.cpp" "$WORK/moc_cardstore.cpp" "$WORK/moc_historystore.cpp" \
    -o "$WORK/cardstore_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui -lQt6Sql 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/cardstore_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
