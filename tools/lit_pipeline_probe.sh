#!/usr/bin/env bash
# ===== 三篇试验论文真实入库探针（与主程序同库 org=ZhiYing）=====
# 用法: bash tools/lit_pipeline_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/litpipeline"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
mkdir -p "$WORK"

echo "==> 生成 moc（PdfParser/PdfOcr/PdfDocStore/HistoryStore/Logger）..."
MOC=/c/Qt/6.8.3/mingw_64/bin/moc.exe
for h in pdf/pdfparser llm/pdfocr pdf/pdfdocstore app/historystore app/logger; do
    name=$(basename "$h")
    "$MOC" "$ROOT/src/$h.h" -o "$WORK/moc_$name.cpp" || exit 1
done

echo "==> 编译文献管线探针..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -DHAVE_QTPDF -DHAVE_OPENCV -DUNICODE -D_UNICODE -DQT_CORE_LIB -DQT_SQL_LIB \
    -DZHIYING_DEV_ROOT=D:/Project/qt-project/Knowledge_Mapping \
    -I"$ROOT/src/pdf" -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/fx" \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I/c/Qt/6.8.3/mingw_64/include/QtNetwork -I/c/Qt/6.8.3/mingw_64/include/QtWidgets \
    -I/c/Qt/6.8.3/mingw_64/include/QtPdf -I/c/Qt/6.8.3/mingw_64/include/QtConcurrent \
    "$ROOT/tools/tests/lit_pipeline_probe.cpp" \
    "$ROOT/tools/tests/appsettings_probe_stub.cpp" \
    "$ROOT/src/pdf/pdfparser.cpp" \
    "$ROOT/src/llm/pdfocr.cpp" \
    "$ROOT/src/llm/llmutils.cpp" \
    "$ROOT/src/pdf/pdfdocstore.cpp" \
    "$ROOT/src/app/historystore.cpp" \
    "$ROOT/src/app/logger.cpp" \
    "$WORK"/moc_*.cpp \
    -o "$WORK/lit_pipeline_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib \
    -lQt6Pdf -lQt6Concurrent -lQt6Widgets -lQt6Network -lQt6Sql -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑入库探针（三篇 → 真实 history.db）..."
PATH="$CLI:$MINGW:$PATH" "$WORK/lit_pipeline_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
