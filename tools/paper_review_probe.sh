#!/usr/bin/env bash
# ===== 多篇综述真链路测验（三篇试验论文，真实网络一次请求）=====
# 用法: bash tools/paper_review_probe.sh [--keep]
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/reviewprobe"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
mkdir -p "$WORK"

echo "==> 生成 moc（Logger）..."
MOC=/c/Qt/6.8.3/mingw_64/bin/moc.exe
"$MOC" "$ROOT/src/app/logger.h" -o "$WORK/moc_logger.cpp" || exit 1

echo "==> 编译综述测验探针..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/fx" \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork \
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets -I/c/Qt/6.8.3/mingw_64/include/QtPdf \
    "$ROOT/tools/tests/paper_review_probe.cpp" \
    "$ROOT/tools/tests/appsettings_probe_stub.cpp" \
    "$ROOT/src/llm/llmutils.cpp" \
    "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_logger.cpp" \
    -o "$WORK/paper_review_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib \
    -lQt6Pdf -lQt6Widgets -lQt6Network -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑综述测验（真实网络）..."
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/paper_review_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
