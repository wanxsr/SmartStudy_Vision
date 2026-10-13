#!/usr/bin/env bash
# ===== 从源码抽取 SSE 解析函数，生成 harness 头文件 =====
# 供 tools/sse_selftest.sh 使用。抽取的是 src/llm/llmutils.cpp 里的真实实现。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/llm/llmutils.cpp"
OUT="${1:?用法: gen_sse_parser.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/llmutils.cpp — do not edit'
    echo '#include <QByteArray>'
    echo '#include <QJsonArray>'
    echo '#include <QJsonDocument>'
    echo '#include <QJsonObject>'
    echo '#include <QList>'
    echo '#include <QString>'
    echo '#include <functional>'
    echo ''
    echo 'namespace LlmUtils {'
    extract_fn "$SRC" '^bool parseSseFrame'
    echo ''
    extract_fn "$SRC" '^int drainSseFrames'
    echo '}'
} > "$OUT"
