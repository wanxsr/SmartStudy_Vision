#!/usr/bin/env bash
# ===== 从源码抽取思维导图材料清洗函数，生成 harness 头文件 =====
# 供 tools/mindmap_livecheck.sh 使用。抽取 src/llm/mindmapgenerator.cpp 匿名空间真实实现
#（buildPrompt 依赖类内类型不可抽取，提示词模板由探针逐字复制）。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/llm/mindmapgenerator.cpp"
OUT="${1:?用法: gen_mindmap_prompts.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/mindmapgenerator.cpp — do not edit'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QVector>'
    echo '#include <QRegularExpression>'
    echo '#include <QSet>'
    echo '#include <algorithm>'
    echo ''
    echo 'namespace MindMapProbe {'
    extract_fn "$SRC" '^qint64 takeTime'
    echo ''
    extract_fn "$SRC" '^const QRegularExpression &listMarkerRe'
    echo ''
    echo '} // namespace MindMapProbe'
} > "$OUT"
echo "已生成 $OUT"
