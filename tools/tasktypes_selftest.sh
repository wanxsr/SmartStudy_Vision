#!/usr/bin/env bash
# ===== 任务类型决策函数自测（离线，纯头文件）=====
# 直接编译 src/task/tasktypes.h（TaskOp/TaskState 枚举 + taskOpName/isBatchOp/
# repeatableAfterDone/taskStateName），锁定任务队列的入队去重与状态机语义。
# 此前状态用中文字符串比较（改文案即破坏状态机），枚举化后用本测试防回归。
# 用法: bash tools/tasktypes_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/tasktypestest"
QT_ROOT="${QT_ROOT:-/c/Qt/6.8.3/mingw_64}"   # Qt 安装根目录可经环境变量覆盖
QT_BIN="$QT_ROOT/bin"
MINGW_BIN="${MINGW_BIN:-/c/Qt/Tools/mingw1310_64/bin}"
mkdir -p "$WORK"

TESTCPP="$WORK/tasktypes_selftest_gen.cpp"
cat > "$TESTCPP" <<'EOF'
#include "tasktypes.h"

#include <QCoreApplication>
#include <QString>
#include <iostream>

static int g_failed = 0;
static void check(const char *name, bool ok)
{
    if (ok) { std::cout << "[PASS] " << name << "\n"; }
    else    { ++g_failed; std::cout << "[FAIL] " << name << "\n"; }
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // ---- taskStateName：枚举 → 展示文字（文案可改，但每个状态必须有非空名）----
    for (TaskState s : { TaskState::Queued, TaskState::Running, TaskState::Ok,
                         TaskState::Failed, TaskState::Cancelled })
        check("stateName non-empty", !taskStateName(s).isEmpty());

    // ---- repeatableAfterDone：完成后是否允许再次入队 ----
    check("Subtitle not repeatable", !repeatableAfterDone(TaskOp::Subtitle));
    check("Polish not repeatable", !repeatableAfterDone(TaskOp::Polish));
    check("Knowledge repeatable", repeatableAfterDone(TaskOp::Knowledge)); // 材料更新后需重抽
    check("Clip repeatable", repeatableAfterDone(TaskOp::Clip));        // 断点类可反复检测
    check("AiClip repeatable", repeatableAfterDone(TaskOp::AiClip));
    check("Summary repeatable", repeatableAfterDone(TaskOp::Summary));  // 否则按钮会失效
    check("Denoise repeatable", repeatableAfterDone(TaskOp::Denoise));  // 幂等缓存生成
    check("Cards repeatable", repeatableAfterDone(TaskOp::Cards));
    check("MindMap repeatable", repeatableAfterDone(TaskOp::MindMap));  // 材料更新后导图过时

    // ---- isBatchOp：参与互斥/总数/自动执行的"批量工作" ----
    check("Subtitle is batch", isBatchOp(TaskOp::Subtitle));
    check("Clip is batch", isBatchOp(TaskOp::Clip));
    check("Silence is batch", isBatchOp(TaskOp::Silence));
    check("Polish is batch", isBatchOp(TaskOp::Polish));
    check("Denoise is batch", isBatchOp(TaskOp::Denoise));
    check("Summary not batch", !isBatchOp(TaskOp::Summary));   // 只读/当前片性质
    check("AiClip not batch", !isBatchOp(TaskOp::AiClip));
    check("Cards not batch", !isBatchOp(TaskOp::Cards));

    // ---- TaskItem 默认态：新任务必须是排队中 ----
    TaskItem item;
    check("new task queued", item.state == TaskState::Queued);
    check("new task not live", !item.live);

    // ---- TaskAddResult 默认值 ----
    TaskAddResult r;
    check("add result zero", r.added == 0 && r.pending == 0 && r.completed == 0);

    if (g_failed > 0) {
        std::cout << g_failed << " case(s) FAILED\n";
        return 1;
    }
    std::cout << "all tasktypes cases passed\n";
    return 0;
}
EOF

if ! PATH="$QT_BIN:$MINGW_BIN:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I"$QT_ROOT/include" -I"$QT_ROOT/include/QtCore" \
    -I"$QT_BIN/include" -I"$ROOT/src/task" \
    "$TESTCPP" -o "$WORK/tasktypes_selftest.exe" \
    -L"$QT_ROOT/lib" -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$QT_BIN:$PATH" "$WORK/tasktypes_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
