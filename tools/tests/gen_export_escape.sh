#!/usr/bin/env bash
# ===== 从源码抽取导出滤镜转义函数，生成 harness 头文件 =====
# 抽取的是 src/export/exportdialog.cpp 匿名空间里的真实实现
# （escapeFilterPath / escapeFilterPathQuoted），不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/export/exportdialog.cpp"
OUT="${1:?用法: gen_export_escape.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/export/exportdialog.cpp — do not edit'
    echo '#include <QString>'
    echo '#include <QString>'
    echo ''
    extract_fn "$SRC" '^QString escapeFilterPath[(]'
    echo ''
    extract_fn "$SRC" '^QString escapeFilterPathQuoted[(]'
} > "$OUT"
