#!/usr/bin/env bash
# ===== 从源码抽取 ASR 切条函数，生成 harness 头文件 =====
# 供 tools/asr_tokens_selftest.sh 使用。抽取 src/subtitle/sensevoiceengine.cpp
# 匿名空间里的真实实现（TokenItem 结构 + tokensToCues）。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/subtitle/sensevoiceengine.cpp"
OUT="${1:?用法: gen_asr_tokens.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/subtitle/sensevoiceengine.cpp — do not edit'
    echo '#include <QString>'
    echo '#include <QVector>'
    echo ''
    echo '#include "../../src/subtitle/subtitletypes.h"'
    echo ''
    extract_fn "$SRC" '^struct TokenItem'
    echo ''
    extract_fn "$SRC" '^QVector<Subtitle::Cue> tokensToCues'
} > "$OUT"
