#!/usr/bin/env bash
# ===== AiClipFinder 集成自测（真实类 + 真实 API，联网）=====
# 链接 src/llm/clipfinder.cpp + llmutils.cpp，跑真实的多段循环、断点命名、取消守卫。
# Key 从 App 设置读（HKCU\Software\ZhiYing\ZhiYing\llm）；未配置则跳过（退出码 0）。
# 用法: bash tools/clipfinder_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/clipfindertest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
MOC="$CLI_PATH/moc.exe"
mkdir -p "$WORK"

echo "==> moc 带 Q_OBJECT 的头 ..."
for H in "$ROOT/src/llm/clipfinder.h" "$ROOT/src/app/logger.h"; do
    NAME="$(basename "$H" .h)"
    PATH="$CLI_PATH:$PATH" "$MOC" "$H" -o "$WORK/moc_$NAME.cpp" \
        -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/subtitle" -I"$ROOT/src/fx" \
        || { echo "[FATAL] moc 失败: $H"; exit 1; }
done

echo "==> 编译 clipfinder 集成自测 ..."
# stubs 放 -I 最前面：settingsdialog.h 命中桩（AppSettings 直读真实 QSettings），
# 避免真的 settingsdialog.cpp 拖入 VideoFx/OpenCV 整条 UI 依赖（同 agent_cloud_probe.sh 的做法）
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -DQT_NETWORK_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork \
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I"$ROOT/tools/tests/stubs" \
    -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/subtitle" -I"$ROOT/src/clip" -I"$ROOT/src/fx" \
    "$ROOT/tools/tests/clipfinder_selftest.cpp" \
    "$ROOT/src/llm/clipfinder.cpp" "$ROOT/src/llm/llmutils.cpp" \
    "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_clipfinder.cpp" "$WORK/moc_logger.cpp" \
    -o "$WORK/clipfinder_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui -lQt6Network -lQt6Sql -lQt6Widgets \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -40 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例（联网，可能耗时 1~2 分钟）..."
PATH="$CLI_PATH:$PATH" "$WORK/clipfinder_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
