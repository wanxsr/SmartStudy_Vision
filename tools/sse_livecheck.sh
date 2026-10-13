#!/usr/bin/env bash
# ===== 内容总结流式（SSE）真实往返校验 =====
# 直接编译并调用 App 里那份 LlmUtils::postChat（真实 Qt 网络路径），打一次真实 GLM，
# 确认正文是分多次增量到达、且拼接结果正确——离线自测覆盖不到 readyRead 信号层。
# Key 从 App 自己的设置里读（HKCU\Software\ZhiYing\ZhiYing\llm），只用于本次请求、不落盘。
# 用法: bash tools/sse_livecheck.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/sselive"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
QT=/c/Qt/6.8.3/mingw_64
mkdir -p "$WORK"

echo "==> 编译流式探针（链接真实的 llmutils.cpp）..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -DQT_NETWORK_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB \
    -I"$QT/include" -I"$QT/include/QtCore" -I"$QT/include/QtNetwork" \
    -I"$QT/include/QtGui" -I"$QT/include/QtWidgets" \
    -I"$ROOT/src/llm" -I"$ROOT/src/app" \
    "$ROOT/src/llm/llmutils.cpp" "$ROOT/tools/tests/stream_probe_main.cpp" \
    -o "$WORK/stream_probe.exe" \
    -L"$QT/lib" -lQt6Core -lQt6Network -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 运行 ..."
PATH="$CLI_PATH:$PATH" "$WORK/stream_probe.exe"
rc=$?
[ "$rc" = 0 ] && echo "==> 通过：流式路径工作正常" || echo "==> 失败（退出码 $rc）"
exit $rc
