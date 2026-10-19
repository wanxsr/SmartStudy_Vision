#!/usr/bin/env bash
# ===== 知识点/字幕成稿写入回归自测 =====
# 复现 NOT NULL 撞 NULL 的历史 bug（snippet/source/model 为空时整批写不进），
# 用真实 KnowledgeStore/HistoryStore + Qt 测试模式隔离库，不触碰真实 AppData。
# 用法: bash tools/knowledgestore_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/kbselftest"
QT="/c/Qt/6.8.3/mingw_64"
MOC="$QT/bin/moc.exe"
GXX="/c/Qt/Tools/mingw1310_64/bin/g++.exe"
mkdir -p "$WORK"

echo "==> moc 带 Q_OBJECT 的头 ..."
for H in "$ROOT/src/app/logger.h" "$ROOT/src/app/historystore.h" "$ROOT/src/kb/knowledgestore.h"; do
    NAME="$(basename "$H" .h)"
    PATH="$QT/bin:$PATH" "$MOC" "$H" -o "$WORK/moc_$NAME.cpp" \
        -I"$ROOT/src/app" -I"$ROOT/src/kb" \
        || { echo "[FATAL] moc 失败: $H"; exit 1; }
done

echo "==> 编译 ..."
if ! "$GXX" -std=gnu++17 -O0 \
    -I"$ROOT/src/app" -I"$ROOT/src/kb" \
    -I"$QT/include" -I"$QT/include/QtCore" -I"$QT/include/QtSql" \
    "$ROOT/tools/tests/knowledgestore_selftest.cpp" \
    "$ROOT/src/kb/knowledgestore.cpp" \
    "$ROOT/src/app/historystore.cpp" "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_logger.cpp" "$WORK/moc_historystore.cpp" "$WORK/moc_knowledgestore.cpp" \
    -o "$WORK/knowledgestore_selftest.exe" \
    -L"$QT/lib" -lQt6Core -lQt6Sql 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$QT/bin:$PATH" "$WORK/knowledgestore_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
