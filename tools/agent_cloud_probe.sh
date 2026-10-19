#!/usr/bin/env bash
# ===== AI 助手云端意图探针 =====
# 用真实在线 Key 打一次 glm-4-flash-250414，校验"提示词 → 严格 JSON → 指令"契约
# （见 tools/tests/agent_cloud_probe.cpp）。未配置 Key 时打印 SKIP 正常退出。
# 用法: bash tools/agent_cloud_probe.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/assistantuiprobe"
QT=/c/Qt/6.8.3/mingw_64
mkdir -p "$WORK"

echo "==> moc + 编译 ..."
"$QT/bin/moc.exe" "$ROOT/src/agent/knowledgeagent.h" -I "$ROOT/src/agent" \
    -I "$QT/include" -I "$QT/include/QtCore" -o "$WORK/moc_knowledgeagent.cpp" || exit 1

# 桩目录放 -I 最前面：settingsdialog.h/logger.h 命中桩，AppSettings 直读真实 QSettings
if ! PATH="$QT/bin:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I "$ROOT/tools/tests/stubs" -I "$ROOT/src/agent" -I "$ROOT/src/app" -I "$ROOT/src/llm" \
    -I "$QT/include" -I "$QT/include/QtCore" -I "$QT/include/QtGui" \
    -I "$QT/include/QtWidgets" -I "$QT/include/QtNetwork" \
    "$ROOT/tools/tests/agent_cloud_probe.cpp" "$ROOT/src/agent/knowledgeagent.cpp" \
    "$WORK/moc_knowledgeagent.cpp" "$ROOT/src/llm/llmutils.cpp" \
    -o "$WORK/agent_cloud_probe.exe" \
    -L"$QT/lib" -lQt6Widgets -lQt6Gui -lQt6Network -lQt6Core 2> "$WORK/cloud_build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/cloud_build.log"; exit 1
fi

echo "==> 运行（真实云端调用一次）..."
PATH="$QT/bin:$PATH" "$WORK/agent_cloud_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
