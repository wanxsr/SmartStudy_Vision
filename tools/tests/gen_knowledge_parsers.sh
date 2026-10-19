#!/usr/bin/env bash
# ===== 从源码抽取知识点解析函数，生成 harness 头文件 =====
# 给 knowledge_selftest.sh（离线用例）与 knowledge_livecheck.sh（真实 API 往返）共用，
# 保证两边校验的都是 src 里那份真实实现，而不是抄来的一份拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/llm/knowledgeextractor.cpp"
OUT="${1:?用法: gen_knowledge_parsers.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/knowledgeextractor.cpp + src/llm/llmutils.cpp — do not edit'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QVector>'
    echo '#include <QPair>'
    echo '#include <QSet>'
    echo '#include <QRegularExpression>'
    echo ''
    echo '// 替身类型：被测函数只用到这些字段'
    echo 'namespace Subtitle { struct Cue { qint64 start = 0; qint64 end = 0; QString text; QStringList keywords; }; }'
    echo 'struct KnowledgePoint { QString path; QString term; QStringList aliases; qint64 startMs = 0; QString snippet; QString source; };'
    echo '// 替身：buildSourceLines 的卡片材料入参（只用到这些成员；subTypeName 为简化实现）'
    echo 'struct KnowledgeCard {'
    echo '    enum Type { Segment = 0, Qa = 1, Breakpoint = 2, Overview = 3 };'
    echo '    int type = Segment;'
    echo '    QString subType;'
    echo '    QString title;'
    echo '    QString summary;'
    echo '    QString detail;'
    echo '    qint64 startMs = 0;'
    echo '    static QString subTypeName(const QString &s)'
    echo '    {'
    echo '        if (s == QLatin1String("keypoint")) return QStringLiteral("重点");'
    echo '        if (s == QLatin1String("concept")) return QStringLiteral("概念");'
    echo '        if (s == QLatin1String("formula")) return QStringLiteral("公式");'
    echo '        if (s == QLatin1String("example")) return QStringLiteral("例题");'
    echo '        return QStringLiteral("总结");'
    echo '    }'
    echo '};'
    echo ''
    echo 'namespace LlmUtils {'
    extract_fn "$ROOT/src/llm/llmutils.cpp" '^QString stripAnsi'
    echo '}'
    echo ''
    echo 'namespace Extracted {'
    grep -E '^constexpr int (kMaxSourceLines|kSnapToleranceMs|kMaxPoints)' "$SRC"
    grep -E '^constexpr qint64 kSectionSlackMs' "$SRC"
    echo 'struct SourceLine { qint64 ms = 0; qint64 endMs = 0; QString text; bool fromClip = false; bool fromCard = false; bool msApprox = false; };'
    echo ''
    extract_fn "$SRC" '^qint64 parseClock'
    echo ''
    extract_fn "$SRC" '^bool takeSectionRange'
    echo ''
    extract_fn "$SRC" '^qint64 takeTime'
    echo ''
    extract_fn "$SRC" '^const QRegularExpression &listMarkerRe'
    echo ''
    extract_fn "$SRC" '^bool isHeaderOnlyLine'
    echo ''
    extract_fn "$SRC" '^QVector<SourceLine> buildSourceLines'
    echo ''
    extract_fn "$SRC" '^QString buildPrompt'
    echo ''
    extract_fn "$SRC" '^QString snippetNear'
    echo ''
    extract_fn "$SRC" '^QVector<KnowledgePoint> parsePoints'
    echo '}'
} > "$OUT"
