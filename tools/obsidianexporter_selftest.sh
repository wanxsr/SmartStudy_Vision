#!/usr/bin/env bash
# ===== Obsidian 导出自测（离线，临时目录）=====
# 编译真实 obsidianexporter + cardstore + historystore + logger（moc 生成），
# AppSettings::obsidianVault 用桩（测试文件内定义，指向临时 Vault）。
# 用法: bash tools/obsidianexporter_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/obsidianexportertest"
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

echo "==> 编译 obsidianexporter 自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets \
    -I"$ROOT/src/kb" -I"$ROOT/src/app" -I"$ROOT/src/subtitle" -I"$ROOT/src/fx" \
    "$ROOT/tools/tests/obsidianexporter_selftest.cpp" "$ROOT/src/kb/obsidianexporter.cpp" \
    "$ROOT/src/kb/cardstore.cpp" "$ROOT/src/app/historystore.cpp" "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_logger.cpp" "$WORK/moc_cardstore.cpp" "$WORK/moc_historystore.cpp" \
    -o "$WORK/obsidianexporter_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui -lQt6Sql 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -40 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/obsidianexporter_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
