#!/usr/bin/env bash
# ===== P0a-1 bounds 对齐验证探针 =====
# 样本：单栏中文报告 / 双栏英文论文 / 横版幻灯 / 源码清单 / 合成扫描页（探针自举生成）
# 产出：docs/probes/p0a_bounds_report.md（逐页数据+坐标系核实+对齐统计）
# 用法: bash tools/pdf_bounds_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/pdfboundsprobe"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
SAMPLES="$ROOT/docs/probes/samples"
REPORT="$ROOT/docs/probes/p0a_bounds_report.md"
mkdir -p "$WORK" "$SAMPLES" "$(dirname "$REPORT")"

ATTN="$SAMPLES/attention_1706.03762.pdf"
[ -f "$ATTN" ] || curl -sL --max-time 90 "https://arxiv.org/pdf/1706.03762v7" -o "$ATTN"

echo "==> 编译 bounds 探针..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I/c/Qt/6.8.3/mingw_64/include/QtPdf \
    "$ROOT/tools/tests/pdf_bounds_probe.cpp" -o "$WORK/pdf_bounds_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Pdf -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -20 "$WORK/build.log"; exit 1
fi

echo "==> 运行探针（覆盖五类样本）..."
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/pdf_bounds_probe.exe" \
    "$REPORT" \
    "$ROOT/contest_work/aic_submit/知映-作品方案-技术报告.pdf" \
    "$ROOT/contest_work/aic_submit/知映-源代码.pdf" \
    "$ROOT/contest_work/aic_submit/知映-答辩PPT-更新版.pdf" \
    "$ATTN"
rc=$?

echo "==> 报告：$REPORT"
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
