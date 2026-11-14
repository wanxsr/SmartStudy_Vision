#!/usr/bin/env bash
# ===== 绘图通道端到端探针（真实网络 + 便携 Python）=====
# LLM 生成 matplotlib 脚本 → PlotRunner 真执行 → plot_output.png 就位判定。
# 用法: bash tools/plot_e2e_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/plote2eprobe"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
mkdir -p "$WORK"

echo "==> 生成 moc（PlotRunner/Logger）..."
MOC=/c/Qt/6.8.3/mingw_64/bin/moc.exe
"$MOC" "$ROOT/src/agent/plotrunner.h" -o "$WORK/moc_plotrunner.cpp" || exit 1
"$MOC" "$ROOT/src/app/logger.h" -o "$WORK/moc_logger.cpp" || exit 1

echo "==> 编译端到端探针..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -DZHIYING_DEV_ROOT=D:/Project/qt-project/Knowledge_Mapping \
    -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/agent" -I"$ROOT/src/fx" \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork \
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets -I/c/Qt/6.8.3/mingw_64/include/QtPdf \
    "$ROOT/tools/tests/plot_e2e_probe.cpp" \
    "$ROOT/tools/tests/appsettings_probe_stub.cpp" \
    "$ROOT/src/llm/llmutils.cpp" \
    "$ROOT/src/agent/plotrunner.cpp" \
    "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_plotrunner.cpp" "$WORK/moc_logger.cpp" \
    -o "$WORK/plot_e2e_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib \
    -lQt6Pdf -lQt6Widgets -lQt6Network -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> exe 旁建 tools/python junction（PlotRunner appDir 候选；探针 exe 不在主构建目录）..."
mkdir -p "$WORK/tools"
cmd //c mklink //J "$(cygpath -w "$WORK/tools/python")" "$(cygpath -w "$ROOT/tools/python")" 2>/dev/null || true
[ -f "$WORK/tools/python/python.exe" ] || { echo "[FATAL] junction 未生效"; exit 1; }

echo "==> 跑端到端（生成→执行→出图）..."
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/plot_e2e_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
