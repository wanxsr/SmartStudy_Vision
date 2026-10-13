#!/usr/bin/env bash
# 从 src/subtitle/sensevoiceengine.cpp 原样抽出 isBgmEventTag，生成可独立编译的内联头。
# 保证自测跑的是产品里的真实函数，而不是测试里重新实现的副本。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$ROOT/src/subtitle/sensevoiceengine.cpp"
OUT="$1"

{
  echo '#include <QString>'
  echo '// 自动生成：tools/tests/gen_bgm_event_tag.sh 抽取自 sensevoiceengine.cpp，勿手改'
  # 从函数签名行开始打印，到列 0 的收尾大括号为止
  awk '/^bool isBgmEventTag\(/{f=1} f{print} f&&/^\}/{exit}' "$SRC"
} > "$OUT"

grep -q "isBgmEventTag" "$OUT" || { echo "抽取失败：$OUT 中没有 isBgmEventTag" >&2; exit 1; }
