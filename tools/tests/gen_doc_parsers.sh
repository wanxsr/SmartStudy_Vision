#!/usr/bin/env bash
# ===== 从源码抽取 自测题/关键画面 解析纯函数，生成 harness 头文件 =====
# 供 tools/doc_parsers_selftest.sh 使用。抽取的是 src/llm/quizgenerator.cpp 与
# src/llm/keyframepicker.cpp 里的真实实现（QuizParse::parseResponse /
# KeyframeParse::parsePickResponse），不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${1:?用法: gen_doc_parsers.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/{quizgenerator,keyframepicker}.cpp — do not edit'
    echo '#include <QJsonArray>'
    echo '#include <QJsonDocument>'
    echo '#include <QJsonObject>'
    echo '#include <QSet>'
    echo '#include <QString>'
    echo '#include <QVector>'
    echo '#include "docassettypes.h"'
    echo '#include "keyframepicker.h"'
    echo ''
    echo 'namespace QuizParse {' // 头文件声明在 quizgenerator.h（harness 不含它，此处补）
    echo 'QVector<QuizItem> parseResponse(const QString &text, int maxCount);'
    echo '}'
    echo ''
    extract_fn "$ROOT/src/llm/quizgenerator.cpp" '^QVector<QuizItem> QuizParse::parseResponse'
    extract_fn "$ROOT/src/llm/keyframepicker.cpp" '^QVector<KeyframePick> KeyframeParse::parsePickResponse'
} > "$OUT"
