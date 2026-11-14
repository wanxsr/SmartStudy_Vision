#!/usr/bin/env bash
# ===== 缺口4·扫描件 OCR 实测探针（真实网络 + 真实 Key，约 1~3 分钟）=====
# 合成有真值扫描件（3 页已知中英文）→ PdfOcr 真链路识别 → 行级命中率/LCS 覆盖报告。
# 用法: bash tools/scan_ocr_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/scanocrprobe"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
mkdir -p "$WORK"

echo "==> 生成 moc（PdfOcr/Logger）..."
MOC=/c/Qt/6.8.3/mingw_64/bin/moc.exe
"$MOC" "$ROOT/src/llm/pdfocr.h" -o "$WORK/moc_pdfocr.cpp" || exit 1
"$MOC" "$ROOT/src/app/logger.h" -o "$WORK/moc_logger.cpp" || exit 1

echo "==> 编译 OCR 实测探针..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/fx" \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork \
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets -I/c/Qt/6.8.3/mingw_64/include/QtPdf \
    "$ROOT/tools/tests/scan_ocr_probe.cpp" \
    "$ROOT/tools/tests/appsettings_probe_stub.cpp" \
    "$ROOT/src/llm/pdfocr.cpp" \
    "$ROOT/src/llm/llmutils.cpp" \
    "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_pdfocr.cpp" "$WORK/moc_logger.cpp" \
    -o "$WORK/scan_ocr_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib \
    -lQt6Pdf -lQt6Widgets -lQt6Network -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑 OCR 实测（3 页真值）..."
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/scan_ocr_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
