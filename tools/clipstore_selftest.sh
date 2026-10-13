#!/usr/bin/env bash
# ===== 断点存储自测（离线）=====
# 编译真实 ClipStore + HistoryStore（DB 后端）+ 真实 Logger（moc 生成），
# 用独立 org/app 隔离，不碰真实 history.db。
# 重点：重跑「检测断点」替换旧结果（不越堆越多）、只换同类型、手动断点永不被挤掉。
# 用法: bash tools/clipstore_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/clipstoretest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
MOC="$CLI_PATH/moc.exe"
mkdir -p "$WORK"

# 带 Q_OBJECT 的类（Logger / ClipStore / HistoryStore）都要 moc 产物；
# stub 头用不上——源文件同目录的真实头会被优先命中。
echo "==> moc 带 Q_OBJECT 的头 ..."
for H in "$ROOT/src/app/logger.h" "$ROOT/src/clip/clipstore.h" "$ROOT/src/app/historystore.h"; do
    NAME="$(basename "$H" .h)"
    PATH="$CLI_PATH:$PATH" "$MOC" "$H" -o "$WORK/moc_$NAME.cpp" \
        -I"$ROOT/src/app" -I"$ROOT/src/clip" -I"$ROOT/src/subtitle" \
        || { echo "[FATAL] moc 失败: $H"; exit 1; }
done

echo "==> 编译 clipstore 自测 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I"$ROOT/src/clip" -I"$ROOT/src/app" \
    "$ROOT/tools/tests/clipstore_selftest.cpp" "$ROOT/src/clip/clipstore.cpp" \
    "$ROOT/src/app/historystore.cpp" "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_logger.cpp" "$WORK/moc_clipstore.cpp" "$WORK/moc_historystore.cpp" \
    -o "$WORK/clipstore_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui -lQt6Sql 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/clipstore_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
