#!/usr/bin/env bash
# ===== 从源码抽取提炼分块/解析/合并与画面采样函数，生成 harness 头文件 =====
# 供 tools/qa_extract_selftest.sh 使用。抽取的是 src/llm/qaagent.cpp 里
# QaExtract / QaScan 命名空间的真实实现（含其引用的 qaHms/timedLineRegex/
# normalizeItemText 私有助手，同样取自源文件），不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/llm/qaagent.cpp"
OUT="${1:?用法: gen_qa_extract.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/qaagent.cpp — do not edit'
    echo '#include "subtitletypes.h"'
    echo '#include <QChar>'
    echo '#include <QPair>'
    echo '#include <QRegularExpression>'
    echo '#include <QString>'
    echo '#include <QVector>'
    echo '#include <algorithm>'
    echo '#include <QtGlobal>'
    echo ''
    # 带限定名的类外定义须先有命名空间内声明
    echo 'namespace QaExtract {'
    echo 'QVector<QString> splitTranscriptChunks(const QVector<Subtitle::Cue> &cues, int budget);'
    echo 'QVector<QPair<qint64, QString>> parseTimedItems(const QString &text);'
    echo 'QString mergeTimedItems(const QVector<QString> &outputs);'
    echo '}'
    echo 'namespace QaScan {'
    echo 'QVector<qint64> sampleTimestamps(qint64 horizonMs, int maxFrames, qint64 minIntervalMs);'
    echo '}'
    echo ''
    # 函数体引用的私有助手（匿名命名空间自由函数，先于使用它的函数输出）
    extract_fn "$SRC" '^QString qaHms'
    extract_fn "$SRC" '^const QRegularExpression &timedLineRegex'
    extract_fn "$SRC" '^QString normalizeItemText'
    echo ''
    extract_fn "$SRC" '^QVector<QString> QaExtract::splitTranscriptChunks'
    extract_fn "$SRC" '^QVector<QPair<qint64, QString>> QaExtract::parseTimedItems'
    extract_fn "$SRC" '^QString QaExtract::mergeTimedItems'
    extract_fn "$SRC" '^QVector<qint64> QaScan::sampleTimestamps'
} > "$OUT"
