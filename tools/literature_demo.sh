#!/usr/bin/env bash
# ===== 文献能力真实演示（离屏 + 真实网络 + 真实 Key + 真实意图解析）=====
# Phase1 意图解析（AgentRules 真实现）→ Phase2 检索+LLM 点评 → Phase3 两篇对比表
# 产物：build/litdemo/01_文献检索演示.md / 02_文献对比演示.md
# 注意：读主程序真实 QSettings Key（org=ZhiYing/ZhiYing，只读）；不触碰任何存储。
# 用法: bash tools/literature_demo.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/litdemo"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
mkdir -p "$WORK"

SRCS=(
    "$ROOT/tools/tests/literature_demo.cpp"
    "$ROOT/tools/tests/appsettings_probe_stub.cpp"
    "$ROOT/src/agent/knowledgeagent.cpp"
    "$ROOT/src/llm/literaturefinder.cpp"
    "$ROOT/src/llm/llmutils.cpp"
    "$ROOT/src/app/logger.cpp"
    "$ROOT/src/app/processregistry.cpp"
)

MOC="/c/Qt/6.8.3/mingw_64/bin/moc.exe"
mkdir -p "$WORK/moc"
INCARGS=(
    -I"$ROOT/src/agent" -I"$ROOT/src/llm" -I"$ROOT/src/app" -I"$ROOT/src/task"
    -I"$ROOT/src/subtitle" -I"$ROOT/src/fx"
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtNetwork
    -I/c/Qt/6.8.3/mingw_64/include/QtSql -I/c/Qt/6.8.3/mingw_64/include/QtConcurrent
    -I/c/Qt/6.8.3/mingw_64/include/QtWidgets
)
for H in agent/knowledgeagent.h llm/literaturefinder.h app/logger.h; do
    base=$(basename "$H" .h)
    "$MOC" "${INCARGS[@]}" "$ROOT/src/$H" -o "$WORK/moc/moc_${base}.cpp" || exit 1
    SRCS+=("$WORK/moc/moc_${base}.cpp")
done

echo "==> 编译演示探针..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    "${INCARGS[@]}" \
    "${SRCS[@]}" -o "$WORK/lit_demo.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib \
    -lQt6Concurrent -lQt6Sql -lQt6Network -lQt6Widgets -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 演示探针编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 运行演示（真实网络+真实 Key，约 2~3 分钟）..."
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/lit_demo.exe"
rc=$?

echo "==> 演示稿目录：$WORK/litdemo/"
[ "${1:-}" = "--keep" ] || true   # 产物目录默认保留（用户要看内容）
exit $rc
