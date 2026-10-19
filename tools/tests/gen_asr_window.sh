#!/usr/bin/env bash
# ===== 从源码抽取实时字幕控制器的覆盖区间工具函数，生成 harness 头文件 =====
# 供 tools/asr_window_selftest.sh 使用。抽取的是 src/subtitle/livesubtitlecontroller.cpp
# 匿名空间里的真实实现（coveredStartAfter / nextUncovered / windowLenMs），不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/subtitle/livesubtitlecontroller.cpp"
OUT="${1:?用法: gen_asr_window.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/subtitle/livesubtitlecontroller.cpp — do not edit'
    echo '#include <QPair>'
    echo '#include <QVector>'
    echo '#include <QtGlobal>'
    echo ''
    extract_fn "$SRC" '^qint64 coveredStartAfter'
    echo ''
    extract_fn "$SRC" '^qint64 nextUncovered'
    echo ''
    extract_fn "$SRC" '^qint64 windowLenMs'
} > "$OUT"
