#!/usr/bin/env bash
# ===== 思维导图 SSE 聚合复现探针（真实 parseSseFrame/drainSseFrames）=====
# 只链 llmutils.obj + AppSettings 桩（见 tools/tests/appsettings_stub.cpp），依赖最小化。
# 用法: bash tools/mindmap_sse_replay.sh <sse.bin> [--chunk N]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug"
QT=/c/Qt/6.8.3/mingw_64
MINGW=/c/Qt/Tools/mingw1310_64
EXE="$BUILD/mindmap_sse_replay.exe"

if [ ! -f "$BUILD/CMakeFiles/ZhiYing.dir/src/llm/llmutils.cpp.obj" ]; then
    echo "[FATAL] 未找到 Debug 构建产物: $BUILD"; exit 1
fi

INC="-I$ROOT/src"
QINC="-I$QT/include -I$QT/include/QtCore -I$QT/include/QtNetwork"

if ! PATH="$QT/bin:$MINGW/bin:$PATH" g++ -std=gnu++17 -O0 -g -fexec-charset=UTF-8 \
    $INC $QINC "$ROOT/tools/tests/mindmap_sse_replay.cpp" "$ROOT/tools/tests/appsettings_stub.cpp" \
    "$BUILD/CMakeFiles/ZhiYing.dir/src/llm/llmutils.cpp.obj" -o "$EXE" \
    -L"$QT/lib" -lQt6Network -lQt6Core -lQt6EntryPoint 2> "$BUILD/sse_replay_link.log"; then
    echo "[FATAL] 链接失败:"; grep -E "undefined|error" "$BUILD/sse_replay_link.log" | head -20; exit 1
fi

PATH="$QT/bin:$MINGW/bin:$PATH" "$EXE" "$@"
