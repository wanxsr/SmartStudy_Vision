#!/usr/bin/env bash
# ===== 常驻 llama-server 端到端探针 =====
# 真实启动 llama-server.exe + 1.5B 模型并推理一次（见 tools/tests/llama_server_probe.cpp），
# 校验 LlamaServer 懒启动/健康轮询/LlmUtils 本地端点全链路。模型缺失时 SKIP。
# 用法: bash tools/llama_server_probe.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/llamaserverprobe"
QT=/c/Qt/6.8.3/mingw_64
mkdir -p "$WORK"

echo "==> moc + 编译 ..."
"$QT/bin/moc.exe" "$ROOT/src/llm/llamaserver.h" -I "$ROOT/src/llm" \
    -I "$QT/include" -I "$QT/include/QtCore" -o "$WORK/moc_llamaserver.cpp" || exit 1

# 桩目录放 -I 最前面：settingsdialog.h/logger.h 命中桩（AppSettings 直读真实 QSettings）
if ! PATH="$QT/bin:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I "$ROOT/tools/tests/stubs" -I "$ROOT/src/llm" -I "$ROOT/src/app" \
    -I "$QT/include" -I "$QT/include/QtCore" -I "$QT/include/QtGui" \
    -I "$QT/include/QtWidgets" -I "$QT/include/QtNetwork" \
    "$ROOT/tools/tests/llama_server_probe.cpp" "$ROOT/src/llm/llamaserver.cpp" \
    "$WORK/moc_llamaserver.cpp" "$ROOT/src/llm/llmutils.cpp" \
    "$ROOT/src/app/processregistry.cpp" \
    -o "$WORK/llama_server_probe.exe" \
    -L"$QT/lib" -lQt6Widgets -lQt6Gui -lQt6Network -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 运行（真实拉起 llama-server，首次加载模型约 10~20s）..."
PATH="$QT/bin:$PATH" "$WORK/llama_server_probe.exe"
rc=$?
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
