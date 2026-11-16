#!/usr/bin/env bash
# ===== 从源码抽取 PDF 对齐/页锚点函数，生成 harness 头文件 =====
# 抽取的是 src/pdf/pdfaligner.cpp 的真实实现（PdfAlign 全组纯函数）与
# src/llm/llmutils.cpp 的 linkifyPageRefs——不是另抄的拷贝（仓库约定）。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ALIGN_SRC="$ROOT/src/pdf/pdfaligner.cpp"
LLM_SRC="$ROOT/src/llm/llmutils.cpp"
OUT="${1:?用法: gen_pdf_align.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/pdf/pdfaligner.cpp + src/llm/llmutils.cpp — do not edit'
    echo '#include <QRegularExpression>'
    echo '#include <QSet>'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QVector>'
    echo '#include <algorithm>'
    echo '#include <QPair>'
    echo ''
    # harness 不链 SQL/QObject：PdfAlignRange 以最小布局复刻（与 src/pdf/pdfdocstore.h 一致）；
    # PageTermIndex 同理（与 src/pdf/pdfaligner.h 一致）
    echo 'struct PdfAlignRange { qint64 startMs = 0; qint64 endMs = 0; int page = 0; };'
    echo 'struct PageTermIndex { QVector<QPair<int, QSet<QString>>> pages; };'
    echo ''
    # 默认实参在产品头文件里，harness 无头可引——前置带默认值的原型（定义在后不带默认）
    echo 'int matchPage(const QString &frameText, const PageTermIndex &index, int minScore = 2);'
    echo 'QVector<PdfAlignRange> mergeRanges(const QVector<QPair<qint64, int>> &hits, qint64 maxGapMs = 20000, qint64 tailMs = 8000);'
    echo ''
    # 匿名空间辅助（正则/字符判定）——被抽取函数引用，一并抽出
    extract_fn "$ALIGN_SRC" '^const QRegularExpression &sepRegex'
    echo ''
    extract_fn "$ALIGN_SRC" '^const QRegularExpression &stopRegex'
    echo ''
    extract_fn "$ALIGN_SRC" '^bool isAsciiWord'
    echo ''
    extract_fn "$ALIGN_SRC" '^bool hasCjk'
    echo ''
    # PdfAlign 纯函数组（harness 内去命名空间直接调用）
    extract_fn "$ALIGN_SRC" '^QStringList splitMatchTerms'
    echo ''
    extract_fn "$ALIGN_SRC" '^int termHitCount'
    echo ''
    extract_fn "$ALIGN_SRC" '^PageTermIndex buildIndex'
    echo ''
    extract_fn "$ALIGN_SRC" '^int matchPage'
    echo ''
    extract_fn "$ALIGN_SRC" '^QVector<PdfAlignRange> mergeRanges'
    echo ''
    # 页码锚点链接化（单一实现）
    extract_fn "$LLM_SRC" '^QString linkifyPageRefs'
} > "$OUT"
