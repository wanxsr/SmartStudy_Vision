#!/usr/bin/env bash
# ===== 从源码抽取 AI 助手意图引擎的纯函数，生成 harness 头文件 =====
# 供 tools/agent_rules_selftest.sh 使用。抽取的是 src/agent/knowledgeagent.cpp
# 里的真实实现（离线规则 AgentRules::matchRule / parseTimeTextMs / 关键词抽取辅助 /
# 云端 JSON 解析 parseCommandJson），不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/agent/knowledgeagent.cpp"
OUT="${1:?用法: gen_agent_rules.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/agent/knowledgeagent.cpp — do not edit'
    echo '#include <QJsonArray>'
    echo '#include <QJsonDocument>'
    echo '#include <QJsonObject>'
    echo '#include <QRegularExpression>'
    echo '#include <QSet>'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QVector>'
    echo ''
    # matchRule 依赖的匿名空间辅助 + 白名单，须按依赖顺序一并抽出
    extract_fn "$SRC" '^QString extractGuidance'
    extract_fn "$SRC" '^QString extractSearchKeyword'
    extract_fn "$SRC" '^bool hasEditVerb'
    extract_fn "$SRC" '^const QSet<QString> &knownActions'
    # AgentRules 命名空间内的纯函数（抽取体不含命名空间，此处补上）
    echo 'namespace AgentRules {'
    extract_fn "$SRC" '^qint64 parseTimeTextMs'
    extract_fn "$SRC" '^AgentCommand matchRule'
    extract_fn "$SRC" '^SeekPlan planSeek'
    echo '} // namespace AgentRules'
    # 云端输出的意图 JSON 解析（AgentRules 纯函数，定义在命名空间外带限定名）
    extract_fn "$SRC" '^bool AgentRules::parseCommandJson'
} > "$OUT"
