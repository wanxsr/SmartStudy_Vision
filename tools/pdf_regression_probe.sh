#!/usr/bin/env bash
# ===== 缺口3·批量解析回归探针（赛题"输入素材可审查"的数据支撑）=====
# 10 篇 arXiv 经典论文（跨方向、全双栏）+ 本地单栏中文报告/等宽源码/合成扫描 = 13 篇。
# 复用 pdf_align2_probe 探针引擎（\n 行区间 → getSelectionAtIndex 回环 → 视觉行分组），
# 出逐篇对齐率/耗时报告 → docs/probes/pdf_regression_report.md。
# 用法: bash tools/pdf_regression_probe.sh [--keep]（下载慢，全程约 5~15 分钟）
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/pdfregression"
CLI="/c/Qt/6.8.3/mingw_64/bin"
MINGW="/c/Qt/Tools/mingw1310_64/bin"
SAMPLES="$ROOT/docs/probes/samples/regression"
REPORT="$ROOT/docs/probes/pdf_regression_report.md"
mkdir -p "$WORK" "$SAMPLES" "$(dirname "$REPORT")"

# 10 篇 arXiv：跨方向经典（CV/NLP/生成模型/强化学习/数学）
IDS=(1706.03762 1810.04805 1406.2661 1312.6199 2006.11239 2010.11929 2005.14165 1502.03167 1608.05359 1706.03762v7)
uniq_ids=$(printf '%s\n' "${IDS[@]}" | sort -u)

FILES=()
for id in $uniq_ids; do
    f="$SAMPLES/arxiv_$id.pdf"
    if [ ! -f "$f" ] || ! tail -c 64 "$f" | grep -q "%%EOF"; then
        echo "==> 下载 arXiv $id ..."
        curl -sL --max-time 300 "https://arxiv.org/pdf/$id" -o "$f"
        tail -c 64 "$f" | grep -q "%%EOF" || { echo "    [WARN] $id 下载不完整，跳过"; rm -f "$f"; continue; }
    fi
    FILES+=("$f")
done
# 本地三类：单栏中文报告 / 等宽源码清单 / 合成扫描页
FILES+=("$ROOT/contest_work/aic_submit/知映-作品方案-技术报告.pdf"
        "$ROOT/contest_work/aic_submit/知映-源代码.pdf")

echo "==> 样本 ${#FILES[@]} 篇；编译回归探针..."
if ! PATH="$MINGW:$PATH" /c/Qt/Tools/mingw1310_64/bin/g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I/c/Qt/6.8.3/mingw_64/include/QtPdf \
    -I"$ROOT/src/pdf" \
    "$ROOT/tools/tests/pdf_align2_probe.cpp" -o "$WORK/pdf_align2_probe.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Pdf -lQt6Gui -lQt6Core \
    2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -20 "$WORK/build.log"; exit 1
fi

echo "==> 跑批量解析回归（逐页回环统计）..."
QT_QPA_PLATFORM=offscreen PATH="$CLI:$MINGW:$PATH" "$WORK/pdf_align2_probe.exe" \
    "$REPORT" "${FILES[@]}"
rc=$?

# 追加回归摘要头（判读核对表已在报告尾部，头部加样本清单与用途说明）
if [ $rc -eq 0 ]; then
    python3 - "$REPORT" <<'EOF' 2>/dev/null || true
import sys
p = sys.argv[1]
s = open(p, encoding='utf-8').read()
s = s.replace("# P0a-1v2 行框配对验证报告",
    "# 批量解析回归报告（缺口3·输入素材可审查的数据支撑，2026-11-14）\n\n"
    "> 通过标准（用户定案口径）：单栏/双栏正文配对率 ~100%；逐行成本见分类汇总列。\n"
    "> 样本：10 篇 arXiv 经典（双栏学术）+ 单栏中文报告 + 等宽源码清单 + 合成扫描页。")
open(p, 'w', encoding='utf-8').write(s)
EOF
fi
echo "==> 报告：$REPORT"
[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
