#!/usr/bin/env bash
# ===== 批注 v2 点击行框交互离屏探针 =====
# QT_QPA_PLATFORM=offscreen 实例化真实 PaperLibraryWidget（含 historystore/pdfdocstore
# 真实现+隔离 org/app），端到端验证 布局公式↔QPdfView 实际滚动对齐 / 点击→命中行框→
# 弹批注→落库 / 空白处不落库（见 tools/tests/annotation_click_probe.cpp）。
# 用法: bash tools/annotation_click_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/annotationclickprobe"
QT=/c/Qt/6.8.3/mingw_64
mkdir -p "$WORK"

echo "==> moc + 编译 ..."
"$QT/bin/moc.exe" "$ROOT/src/pdf/paperlibrarywidget.h" -I "$ROOT/src/pdf" \
    -I "$QT/include" -I "$QT/include/QtCore" -I "$QT/include/QtGui" \
    -I "$QT/include/QtWidgets" -I "$QT/include/QtPdf" -I "$QT/include/QtPdfWidgets" \
    -o "$WORK/moc_paperlibrarywidget.cpp" || exit 1
"$QT/bin/moc.exe" "$ROOT/src/pdf/pdfdocstore.h" -I "$ROOT/src/pdf" \
    -I "$QT/include" -I "$QT/include/QtCore" \
    -o "$WORK/moc_pdfdocstore.cpp" || exit 1
"$QT/bin/moc.exe" "$ROOT/src/app/historystore.h" -I "$ROOT/src/app" \
    -I "$QT/include" -I "$QT/include/QtCore" -I "$QT/include/QtSql" \
    -o "$WORK/moc_historystore.cpp" || exit 1
# Logger 是 QObject 版（Q_OBJECT）且被 historystore/pdfdocstore 等同目录引号 include
# 命中——全链路用真 logger（头+实现+moc），不落盘（探针不调 initFileLogging）
"$QT/bin/moc.exe" "$ROOT/src/app/logger.h" -I "$ROOT/src/app" \
    -I "$QT/include" -I "$QT/include/QtCore" \
    -o "$WORK/moc_logger.cpp" || exit 1

# 真实头文件直连（不用 stubs：Logger 是 QObject 版且被 src/app 引号 include 命中，
# 内联桩与之 ODR 冲突——历史教训见 tools/tests/stubs/logger_impl.cpp 注释）
if ! PATH="$QT/bin:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DHAVE_QTPDF \
    -I "$ROOT/src/pdf" -I "$ROOT/src/app" \
    -I "$QT/include" -I "$QT/include/QtCore" -I "$QT/include/QtGui" \
    -I "$QT/include/QtWidgets" -I "$QT/include/QtSql" \
    -I "$QT/include/QtPdf" -I "$QT/include/QtPdfWidgets" \
    "$ROOT/tools/tests/annotation_click_probe.cpp" \
    "$ROOT/src/pdf/paperlibrarywidget.cpp" \
    "$ROOT/src/pdf/pdfdocstore.cpp" \
    "$ROOT/src/pdf/bibexporter.cpp" \
    "$ROOT/src/app/historystore.cpp" \
    "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_logger.cpp" \
    "$WORK/moc_paperlibrarywidget.cpp" \
    "$WORK/moc_pdfdocstore.cpp" \
    "$WORK/moc_historystore.cpp" \
    -o "$WORK/annotation_click_probe.exe" \
    -L"$QT/lib" -lQt6PdfWidgets -lQt6Pdf -lQt6Widgets -lQt6Gui -lQt6Sql -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 运行 ..."
PATH="$QT/bin:$PATH" "$WORK/annotation_click_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
