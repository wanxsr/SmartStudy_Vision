#!/usr/bin/env bash
# ===== LLM 解析链路自测（不依赖 GUI、不跑模型）=====
# 用【从 src 提取的真实解析函数】跑用例：
#   1) 解析单测  合并行恢复（splitMergedNumberedLines）：无换行合并长行/数字串邻接/缺行部分采纳
# 复现自: llmutils.cpp（解析）+ textpolisher.cpp（编辑距离护栏）。
# 历史: 曾含 t_polish（本地 1.5B 真跑校对）——校对已改仅在线（2026-11-10 移除本地
# llama 通道），真跑自测随之移除；解析器与护栏仍被在线通道使用，单测保留。
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/llmselftest"
mkdir -p "$WORK"

CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"   # 运行 harness 所需 Qt DLL

TARGET="${1:-all}"
KEEP=0; [ "${2:-}" = "--keep" ] && KEEP=1
PASS=0; FAIL=0; SKIPED=0
declare -a RESULTS

# 记录单个用例结果
record() { # $1=用例名 $2=ok(1/0) $3=说明
    if [ "$2" = 1 ]; then PASS=$((PASS+1)); RESULTS+=("PASS  $1  $3")
    else FAIL=$((FAIL+1)); RESULTS+=("FAIL  $1  $3"); fi
}

# ============ 0) 构建解析 harness（从 src 提取真实函数） ============
build_harness() {
    echo "==> 提取解析函数并编译 harness ..."
    extract() {
        awk -v re="$2" '{
            if (!capturing && !done) { if ($0 ~ re) { capturing=1; print } next }
            if (capturing) { print; if ($0 ~ /^}$/) { capturing=0; done=1 } }
        }' "$1"
    }
    {
        echo '// GENERATED from src/llm/llmutils.cpp + src/subtitle/textpolisher.cpp — do not edit'
        echo '#include <QHash>'
        echo '#include <QString>'
        echo '#include <QStringList>'
        echo '#include <QVector>'
        echo '#include <QRegularExpression>'
        echo '#include <algorithm>'
        echo ''
        echo 'namespace LlmUtilsGen {'
        extract "$ROOT/src/llm/llmutils.cpp" '^QString stripAnsi'
        extract "$ROOT/src/llm/llmutils.cpp" '^QHash<int, QString> parseNumberedLineMap'
        extract "$ROOT/src/llm/llmutils.cpp" '^QVector<QString> splitMergedNumberedLines'
        extract "$ROOT/src/llm/llmutils.cpp" '^QVector<QString> parseNumberedLines'
        echo '}'
        echo ''
        echo 'namespace EditGuard {'
        extract "$ROOT/src/subtitle/textpolisher.cpp" '^int editDistance'
        extract "$ROOT/src/subtitle/textpolisher.cpp" '^bool editDistanceWithinLimit'
        echo '}'
    } > "$ROOT/tools/tests/parsers_inline.h"
    if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
        -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
        "$ROOT/tools/tests/llm_parsecheck_main.cpp" -o "$WORK/llm_parsecheck.exe" \
        -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core >> "$WORK/harness_build.log" 2>&1; then
        echo "  [FATAL] harness 编译失败:"; tail -15 "$WORK/harness_build.log"; exit 1
    fi
    echo "  harness OK: $WORK/llm_parsecheck.exe"
}

# ============ 1) 解析器单测（不跑模型，纯用例） ============
# 覆盖 2026-10-16 实测回归：1.5B 把整块 30 行连成一个无换行长行，行首锚定解析
# 30 行 -> 0，AI 校对全块失效。splitMergedNumberedLines 须能按行号标记切分恢复。
t_parse() {
    echo "==> [1/1] 解析器合并行恢复单测 (splitMergedNumberedLines)"
    local exe="$WORK/llm_parsecheck.exe"
    local dir="$WORK/parse_cases"; mkdir -p "$dir"
    local nfail=0 ncase=0

    run_case() { # $1=用例名 $2=expected $3=输入文件 $4=期望首行(可空)
        ncase=$((ncase+1))
        local out
        out=$(PATH="$CLI_PATH:$PATH" "$exe" merge "$2" "$3" 2>&1)
        if echo "$out" | grep -q "PARSE_FAIL"; then
            record "parse:$1" 0 "整批被拒"; nfail=$((nfail+1)); return
        fi
        if [ $# -ge 4 ] && [ -n "$4" ]; then
            local first
            first=$(echo "$out" | sed -n '1p' | cut -f2)
            if [ "$first" != "$4" ]; then
                record "parse:$1" 0 "首行不符: $first"; nfail=$((nfail+1)); return
            fi
        fi
        record "parse:$1" 1 "恢复成功"
    }

    run_case_reject() { # $1=用例名 $2=expected $3=输入文件 $4=期望留存行号列表（如 "1 3"）
        ncase=$((ncase + 1))
        local out
        out=$(PATH="$CLI_PATH:$PATH" "$exe" merge "$2" "$3" 2>&1)
        if echo "$out" | grep -q "PARSE_FAIL"; then
            record "parse:$1" 0 "整批被拒（应部分采纳）"; nfail=$((nfail + 1)); return
        fi
        # 校验：留存行号有内容、缺行号留空
        local bad=0 n
        for n in $(seq 1 "$2"); do
            local v
            v=$(echo "$out" | sed -n "${n}p" | cut -f2)
            if echo " $4 " | grep -q " $n "; then
                [ -z "$v" ] && bad=1
            else
                [ -n "$v" ] && bad=1
            fi
        done
        if [ "$bad" = 0 ]; then
            record "parse:$1" 1 "部分采纳：行 $4 修正，其余留空"
        else
            record "parse:$1" 0 "留存/缺失行不符"; nfail=$((nfail + 1))
        fi
    }

    # 用例1：无换行合并长行（真实回归样本，2026-10-16 llama-server 实测输出）
    printf '1. 要是左右对称的吧，所以质心在这条线上，所以这两条线的交点就是2. 质心3. 其实也就是对角线的焦点就是质心4. 再像这个圆吧，过圆心的任何一条直线都能把它分成两个完全对称5. 下面我们来学习第三课，共有六个6. 12345677. 其中第一类题型是规则物体的质心' \
        > "$dir/merged_real.txt"
    run_case "真实合并样本" 7 "$dir/merged_real.txt" "要是左右对称的吧，所以质心在这条线上，所以这两条线的交点就是"

    # 用例2：迷你合并（短行并进上一条物理行）
    printf '1. 甲乙丙丁2. 丙3. 戊己庚辛' > "$dir/merged_mini.txt"
    run_case "迷你合并" 3 "$dir/merged_mini.txt" "甲乙丙丁"

    # 用例3：正常多行输出不受影响（严格路径优先）
    printf '1. 甲乙丙丁\n2. 丙\n3. 戊己庚辛\n' > "$dir/normal.txt"
    run_case "正常多行" 3 "$dir/normal.txt" "甲乙丙丁"

    # 用例4：行内数字串与下一行行号同数字邻接（"…倒数123"+"3."→"1233."）
    printf '1. 第一句内容2. 倒数1233. 第三句内容' > "$dir/digit_run.txt"
    run_case "数字串邻接" 3 "$dir/digit_run.txt" "第一句内容"

    # 用例5：缺行部分采纳（2026-10-16 语义变更）：找到的行照常修正、缺行留空保留原文。
    # 实测场景：1.5B 对 30 行块主动省略 10 行"冗余"内容（显式禁令拦不住），
    # 全有全无会让整块校对白跑——部分采纳让找到的行不陪葬
    printf '1. 甲乙丙丁\n3. 戊己庚辛' > "$dir/missing.txt"
    run_case_reject "缺行部分采纳" 3 "$dir/missing.txt" "1 3"

    if [ "$nfail" -gt 0 ]; then
        record parse 0 "$nfail/$ncase 用例失败"
    else
        record parse 1 "$ncase/$ncase 用例通过"
    fi
}

# ============ 主流程 ============
run_one() { # $1=函数 $2=用户键 $3=开关
    case "$3" in all|"$2") "$1" ;; *) SKIPED=$((SKIPED+1)); echo "（跳过 $2）" ;; esac
}

build_harness
run_one t_parse    "parse"    "$TARGET"

echo ""
echo "==================== 结果汇总 ===================="
for r in "${RESULTS[@]}"; do echo "  $r"; done
echo "-------------------------------------------------"
echo "  PASS=$PASS  FAIL=$FAIL  SKIP=$SKIPED"
[ "$KEEP" = 0 ] && rm -f "$WORK"/*.txt "$WORK"/*.log 2>/dev/null
[ "$FAIL" -gt 0 ] && exit 1
exit 0
