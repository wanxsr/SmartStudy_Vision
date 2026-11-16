#!/usr/bin/env bash
# ===== 从源码抽取文献响应解析函数，生成 harness 头文件 =====
# 抽取的是 src/llm/literaturefinder.cpp 的真实实现（LitParse 组）——不是另抄的拷贝。
#   $1 = 输出头文件路径
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/src/llm/literaturefinder.cpp"
OUT="${1:?用法: gen_literature_parse.sh <输出头文件>}"

# shellcheck source=tools/tests/awk_extract.sh
source "$HERE/awk_extract.sh"

{
    echo '// GENERATED from src/llm/literaturefinder.cpp — do not edit'
    echo '#include <QJsonArray>'
    echo '#include <QJsonDocument>'
    echo '#include <QJsonObject>'
    echo '#include <QJsonValue>'
    echo '#include <QString>'
    echo '#include <QStringList>'
    echo '#include <QVector>'
    echo '#include <QXmlStreamReader>'
    echo '#include <algorithm>'
    echo ''
    # harness 无产品头可引：PaperInfo 以最小布局复刻（与 src/llm/literaturefinder.h 一致）
    cat << 'EOFSTRUCT'
struct PaperInfo
{
    QString title;
    QStringList authors;
    int year = 0;
    QString venue;
    int citationCount = -1;
    int influentialCount = -1;
    QString abstract;
    QString pdfUrl;
    QString externalId;
    QString source;
};
EOFSTRUCT
    echo ''
    echo 'namespace LitParse {'
    # 匿名空间辅助（s2ItemToPaper 被 parseS2Response 引用，一并抽出）
    extract_fn "$SRC" '^PaperInfo s2ItemToPaper'
    echo ''
    extract_fn "$SRC" '^QVector<PaperInfo> parseS2Response'
    echo ''
    extract_fn "$SRC" '^QVector<PaperInfo> parseArxivAtom'
    echo ''
    echo '} // namespace LitParse'
} > "$OUT"
