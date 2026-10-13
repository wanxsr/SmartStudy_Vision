#!/usr/bin/env bash
# ===== 从源码抽取断点识别/命名提示词构造函数，生成 harness 头文件 =====
# 供 tools/clip_livecheck.sh 使用。抽取的是 src/llm/clipfinder.cpp 匿名空间里的真实实现。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/llm/clipfinder.cpp"
OUT="${1:?用法: gen_clip_prompts.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/clipfinder.cpp — do not edit'
    echo '#include "subtitletypes.h"'
    echo '#include <QString>'
    echo '#include <QVector>'
    echo '#include <algorithm>'
    echo ''
    echo 'namespace ClipPrompts {'
    # 匿名空间里的阈值常量（被 targetCount / buildFindPrompt 引用，须一并带上）
    grep -E '^constexpr ' "$SRC"
    echo ''
    # 匿名空间里的纯函数：hms / targetCount / thinTo / buildFindPrompt / buildLabelPrompt
    extract_fn "$SRC" '^QString hms'
    echo ''
    extract_fn "$SRC" '^QString cleanLabel'
    echo ''
    extract_fn "$SRC" '^int targetCount'
    echo ''
    extract_fn "$SRC" '^QVector<QPair<qint64, QString>> thinTo'
    echo ''
    extract_fn "$SRC" '^QString buildFindPrompt'
    echo ''
    extract_fn "$SRC" '^QString buildLabelPrompt'
    echo '}'
} > "$OUT"
