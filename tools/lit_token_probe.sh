#!/usr/bin/env bash
# ===== P0a-2 深读预算校准探针（真实网络 + 主程序真实 Key）=====
# 考题分两组独立记录：叙述组验 token 预算；表格组验文本层保真度（含 Table 3 原样摘录）。
# 两个预算模式：A=9000 字符（现状口径）/ B=全篇。逐请求记录首 token 延迟与总耗时。
# 产物：docs/probes/p0a_calibration_report.md + table3_excerpt.txt + answer_*.md
# 用法: bash tools/lit_token_probe.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/littokenprobe"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
OUT="$ROOT/docs/probes"
mkdir -p "$WORK" "$OUT"

ATTN="$OUT/samples/attention_1706.03762.pdf"

echo "==> 编译校准探针..."
MOC="/c/Qt/6.8.3/mingw_64/bin/moc.exe"
mkdir -p "$WORK/moc"
"$MOC" -I"$ROOT/src/app" "$ROOT/src/app/logger.h" -o "$WORK/moc/moc_logger.cpp" || exit 1
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/fx" \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork \
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets \
    -I/c/Qt/6.8.3/mingw_64/include/QtPdf \
    "$ROOT/tools/tests/lit_token_probe.cpp" \
    "$ROOT/tools/tests/appsettings_probe_stub.cpp" \
    "$ROOT/src/llm/llmutils.cpp" \
    "$ROOT/src/app/logger.cpp" \
    "$WORK/moc/moc_logger.cpp" \
    -o "$WORK/lit_token_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib \
    -lQt6Pdf -lQt6Widgets -lQt6Network -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 运行校准探针（8 次真实问答，约 2~4 分钟）..."
# QGuiApplication（QPdfDocument 需要）；org=ZhiYing 读主程序真实 Key
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/lit_token_probe.exe"
rc=$?

echo "==> 报告：$OUT/p0a_calibration_report.md"
exit $rc
