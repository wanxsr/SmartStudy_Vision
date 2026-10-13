#!/usr/bin/env bash
# ===== 从源码抽取答疑检索切词函数，生成 harness 头文件 =====
# 供 tools/qa_terms_selftest.sh 使用。抽取的是 src/llm/qaagent.cpp 里
# QaTerms::splitTerms 的真实实现（含其引用的 kMaxTerms 常量，同样取自源文件），
# 不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/llm/qaagent.cpp"
OUT="${1:?用法: gen_qa_terms.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/qaagent.cpp — do not edit'
    echo '#include <QRegularExpression>'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QtGlobal>'
    echo ''
    # 函数体引用的检索词数上限（与真实源文件保持一致）
    grep -E '^constexpr int kMaxTerms' "$SRC" | head -1
    echo ''
    # 带限定名的类外定义须先有命名空间内声明
    echo 'namespace QaTerms {'
    echo 'QStringList splitTerms(const QString &question);'
    echo 'QStringList splitSearchTerms(const QString &text);'
    echo '}'
    echo ''
    # 切词依赖的两个正则访问器（匿名命名空间自由函数，先于使用它的函数输出）
    extract_fn "$SRC" '^const QRegularExpression &termSepRegex'
    extract_fn "$SRC" '^const QRegularExpression &termStopRegex'
    echo ''
    extract_fn "$SRC" '^QStringList QaTerms::splitTerms'
    extract_fn "$SRC" '^QStringList QaTerms::splitSearchTerms'
} > "$OUT"
