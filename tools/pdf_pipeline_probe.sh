#!/usr/bin/env bash
# ===== PDF 讲义闭环 + 文献检索 联合探针（离屏 QCoreApplication）=====
# 直编所需源文件（HAVE_QTPDF 已装）+ AppSettings 桩隔离 GUI/真库：
#   Phase A：QPdfWriter 生成 → PdfParser 解析 → PdfDocStore 存取/新鲜度/关联/对齐
#   Phase B：LiteratureFinder 真实网络（S2 检索/精确匹配/arXiv PDF 真下载）
# QSettings org=ZhiYingProbe → history.db 落 Roaming/ZhiYingProbe/，与主程序数据隔离。
# 用法: bash tools/pdf_pipeline_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/pdfprobe"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
mkdir -p "$WORK"

SRCS=(
    "$ROOT/tools/tests/pipeline_probe.cpp"
    "$ROOT/tools/tests/appsettings_probe_stub.cpp"
    "$ROOT/src/pdf/pdfparser.cpp"
    "$ROOT/src/pdf/pdfdocstore.cpp"
    "$ROOT/src/llm/pdfocr.cpp"
    "$ROOT/src/llm/literaturefinder.cpp"
    "$ROOT/src/llm/llmutils.cpp"
    "$ROOT/src/app/historystore.cpp"
    "$ROOT/src/app/logger.cpp"
    "$ROOT/src/app/processregistry.cpp"
)

# QObject 子类跑 moc（vtable/信号由 moc_xxx.cpp 提供）
MOC="/c/Qt/6.8.3/mingw_64/bin/moc.exe"
mkdir -p "$WORK/moc"
INCARGS=(
    -I"$ROOT/src/pdf" -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/task"
    -I"$ROOT/src/subtitle" -I"$ROOT/src/fx"
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork
    -I/c/Qt/6.8.3/mingw_64/include/QtSql -I/c/Qt/6.8.3/mingw_64/include/QtConcurrent
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets -I/c/Qt/6.8.3/mingw_64/include/QtPdf
)
for H in pdf/pdfparser.h pdf/pdfdocstore.h llm/pdfocr.h llm/literaturefinder.h \
         app/historystore.h app/logger.h app/processregistry.h; do
    base=$(basename "$H" .h)
    "$MOC" "${INCARGS[@]}" "$ROOT/src/$H" -o "$WORK/moc/moc_${base}.cpp" || exit 1
    SRCS+=("$WORK/moc/moc_${base}.cpp")
done

echo "==> 编译探针（HAVE_QTPDF）..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -DHAVE_QTPDF \
    -I"$ROOT/src/pdf" -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/task" \
    -I"$ROOT/src/subtitle" -I"$ROOT/src/fx" \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork \
    -I/c/Qt/6.8.3/mingw_64/include/QtSql -I/c/Qt/6.8.3/mingw_64/include/QtConcurrent \
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets -I/c/Qt/6.8.3/mingw_64/include/QtPdf \
    "${SRCS[@]}" -o "$WORK/pipeline_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib \
    -lQt6Pdf -lQt6Widgets -lQt6Concurrent -lQt6Sql -lQt6Network -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 探针编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 运行探针（含真实网络请求，最长 ~3 分钟）..."
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/pipeline_probe.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
