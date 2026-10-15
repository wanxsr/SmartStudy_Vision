#!/usr/bin/env bash
# ===== AI 助手对话窗离屏探针 =====
# QT_QPA_PLATFORM=offscreen 实例化 AssistantDialog 走一遍全部消息路径与
# linkifyTimestamps（见 tools/tests/assistant_ui_probe.cpp）。
# 用法: bash tools/assistant_ui_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/assistantuiprobe"
QT=/c/Qt/6.8.3/mingw_64
mkdir -p "$WORK"

echo "==> moc + 编译 ..."
"$QT/bin/moc.exe" "$ROOT/src/agent/assistantdialog.h" -I "$ROOT/src/agent" \
    -I "$QT/include" -I "$QT/include/QtCore" -I "$QT/include/QtGui" -I "$QT/include/QtWidgets" \
    -o "$WORK/moc_assistantdialog.cpp" || exit 1

# 桩目录放 -I 最前面：settingsdialog.h/logger.h 命中桩；assistantdialog 用
# LlmUtils::formatDuration（10-08 起）→ 连 llmutils.cpp + QtNetwork
if ! PATH="$QT/bin:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I "$ROOT/tools/tests/stubs" -I "$ROOT/src/llm" -I "$ROOT/src/agent" -I "$ROOT/src/app" \
    -I "$QT/include" -I "$QT/include/QtCore" \
    -I "$QT/include/QtGui" -I "$QT/include/QtWidgets" -I "$QT/include/QtNetwork" \
    "$ROOT/tools/tests/assistant_ui_probe.cpp" "$ROOT/src/agent/assistantdialog.cpp" \
    "$WORK/moc_assistantdialog.cpp" "$ROOT/src/llm/llmutils.cpp" -o "$WORK/assistant_ui_probe.exe" \
    -L"$QT/lib" -lQt6Widgets -lQt6Gui -lQt6Network -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 运行 ..."
PATH="$QT/bin:$PATH" "$WORK/assistant_ui_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
