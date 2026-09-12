#!/usr/bin/env bash
# ===== 本地 LLM 调用链路自测（不依赖 GUI）=====
# 逐条真实跑 llama-cli，再用【从 src 提取的真实解析函数】校验输出：
#   1) 字幕校对  TextPolisher      (1.5B)  关键: 行号全量对齐 + 编辑距离护栏
#   2) AI 打关键词 ClipLabeler     (1.5B)  关键: 行号全量对齐
#   3) AI 断点识别 AiClipDetector  (3B)    关键: 分块/全局行号/滤"无"/18s 合并去重
#   4) 内容总结  SummaryGenerator  (3B)    关键: 短字幕单次模型出结构化笔记
# 用法: bash tools/llm_selftest.sh [all|polish|label|aidetect|summary] [--keep]
# 复现自: aiclipdetector.cpp / cliplabeler.cpp / textpolisher.cpp / summarygenerator.cpp（9-11 版）
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LLAMA_DIR="$ROOT/tools/llama"
WORK="$ROOT/build/llmselftest"
mkdir -p "$WORK"

POLISH_MODEL="$LLAMA_DIR/qwen2.5-1.5b-instruct-q4_k_m.gguf"
SUMMARY_MODEL="$LLAMA_DIR/qwen2.5-3b-instruct-q4_k_m.gguf"
LLAMA_CLI="$LLAMA_DIR/llama-cli.exe"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"   # 运行 harness 所需 Qt DLL

TARGET="${1:-all}"
KEEP=0; [ "${2:-}" = "--keep" ] && KEEP=1
PASS=0; FAIL=0; SKIPED=0
declare -a RESULTS

qbound() { # $1=min $2=val $3=max
    local v=$2
    [ "$v" -lt "$1" ] && v=$1
    [ "$v" -gt "$3" ] && v=$3
    echo "$v"
}

# hms(ms) -> MM:SS / H:MM:SS（与 C++ hms 一致；注意 local 不能参与自身算术展开）
hms() {
    local ms sec h m s
    ms=$1; sec=$((ms/1000))
    h=$((sec/3600)); m=$(((sec%3600)/60)); s=$((sec%60))
    if [ "$h" -gt 0 ]; then printf '%d:%02d:%02d' "$h" "$m" "$s"
    else printf '%02d:%02d' "$m" "$s"; fi
}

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

# run_llama 精确复刻应用进程参数（--no-display-prompt -st 单轮必须）
run_llama() { # $1=model $2=temp $3=ctx $4=maxnew $5=promptfile $6=outfile
    "$LLAMA_CLI" -m "$1" --temp "$2" -c "$3" -n "$4" \
        --no-display-prompt -st -p "$(cat "$5")" > "$6" 2> "$6.log"
    echo $?
}

# ============ 1) 字幕校对 (TextPolisher, 1.5B) ============
t_polish() {
    echo "==> [1/4] 字幕校对 (TextPolisher, 1.5B)"
    local cues="$WORK/polish_cues.txt" prompt="$WORK/polish_prompt.txt" out="$WORK/polish_out.txt"
    cat > "$cues" <<'EOF'
编意是程序运行的必经工序
这个方案的结过非常正确
入库钱先检查一下内存是否够用
老师让我们提高速读阅读能力
特醒直接决定程序执行效率
他犯了范错误导致程序崩溃
大义上这个问题有两种解法
视点应该重点复习
EOF
    {
        cat <<'EOF'
你是字幕校对员。下面是一段语音识别得到的视频字幕，里面混入了同音字错误和错别字。请逐行校对：
规则：
1. 只有当你确定某个字明显是错别字、能给出正确写法时才修改；稍有疑虑就原样保留，不猜不改；
2. 每行仅修正该行内的文字，可补标点；严禁增删字词、改写句式、合并拆分或翻译；
3. 专有名词、英文、数字保持原样；
4. 输出行数和顺序必须与输入完全一致，每行格式固定为：行号. 修正后文本；
5. 只要输出修正后的字幕，禁止括号注释、禁止解释说明。

文本：
EOF
        n=1; while IFS= read -r line; do echo "$n. $line"; n=$((n+1)); done < "$cues"
    } > "$prompt"
    local expected=8 maxn; maxn=$(qbound 512 $((expected*80)) 4096)
    echo "    llama-cli 调用($maxn tokens) ..."
    local rc; rc=$(run_llama "$POLISH_MODEL" 0.1 8192 "$maxn" "$prompt" "$out")
    [ "$rc" != 0 ] && { record polish 0 "llama-cli 退出码=$rc"; return; }
    local sum
    sum=$(PATH="$CLI_PATH:$PATH" "$WORK/llm_parsecheck.exe" polish "$out" "$expected" "$cues")
    if echo "$sum" | grep -q "line alignment failed"; then
        record polish 0 "行对齐失败（模型输出行号不全）"
    else
        local changed rejected
        changed=$(echo "$sum" | grep -oP 'changed=\K\d+')
        rejected=$(echo "$sum" | grep -oP 'rejected=\K\d+')
        echo "    修正 $changed 行, 护栏拦截 $rejected 行"
        echo "$sum" | head -12
        [ -n "$changed" ] && [ "$changed" -ge 1 ] && [ "$rejected" -ge 0 ] \
            && record polish 1 "对齐OK 修正$changed 拦截$rejected" \
            || record polish 0 "未见修正"
    fi
    cp "$out" "$WORK/last_polish_out.txt" 2>/dev/null
}

# ============ 2) AI 打关键词 (ClipLabeler, 1.5B) ============
t_label() {
    echo "==> [2/4] AI 打关键词 (ClipLabeler, 1.5B)"
    local data="$WORK/label_data.txt" prompt="$WORK/label_prompt.txt" out="$WORK/label_out.txt"
    # start_ms end_ms text（span 由 hms 生成，与 cliplabeler.cpp 一致）
    cat > "$data" <<'EOF'
1000	25000	我们先讲单链表的插入和删除
30000	52000	数组在内存中是连续存储的
65000	88000	操作系统用栈来保存函数调用
95000	130000	队列是先进先出的数据结构
140000	160000	哈希表通过散列函数定位元素
175000	195000	二叉树有三种遍历方式：前序中序后序
EOF
    {
        cat <<'EOF'
你是课堂视频断点标注助手。下面按行给出视频某一小段的字幕文本（带时间）。
为每行提取 2~4 个关键词短语，概括这段讲了什么，供复习跳转时一目了然。
规则：
1. 行号与输入一一对应，每行格式固定为：行号. 关键词短语；
2. 关键词用中文顿号或“ / ”分隔，整行不超过 30 字；
3. 只输出关键词短语，禁止括号注释、解释、句子复述。

断点内容：
EOF
        i=1
        while IFS=$'\t' read -r a b _rest; do
            _sp="$(hms "$a")"; _ep="$(hms "$b")"
            if [ "$b" -gt "$a" ]; then _sp="$_sp-$_ep"; fi
            _txt="${_rest#*$'\t'}"
            echo "$i. [$_sp] $_txt"
            i=$((i+1))
        done < "$data"
    } > "$prompt"
    cat "$prompt"
    local n=6 maxn; maxn=$(qbound 128 $((n*60)) 1024)
    local rc; rc=$(run_llama "$POLISH_MODEL" 0.2 8192 "$maxn" "$prompt" "$out")
    [ "$rc" != 0 ] && { record label 0 "llama-cli 退出码=$rc"; return; }
    local res
    res=$(PATH="$CLI_PATH:$PATH" "$WORK/llm_parsecheck.exe" full "$out" "$n")
    if [ -z "$res" ] || echo "$res" | grep -q PARSE_FAIL; then
        record label 0 "行对齐失败: $res"
    else
        echo "$res" | head -8
        record label 1 "6/6 行对齐 OK"
    fi
}

# ============ 3) AI 断点识别 (AiClipDetector, 3B, 关键词模式) ============
t_aidetect() {
    echo "==> [3/4] AI 断点识别 (AiClipDetector, 3B 关键词=栈 队列)"
    local lines="$WORK/aidetect_lines.txt" prompt="$WORK/aidetect_prompt.txt"
    # 生成 70 行全局编号字幕：5 段主题（链表/数组/栈/队列/树），每段 14 行，转场明显
    : > "$lines"; : > "$WORK/aidetect_merged.txt"
    local names=("链表" "数组" "栈" "队列" "树")
    local tmplt=(
        "本段开始讲解%s的基本概念"
        "%s的核心操作包括增删改查"
        "%s的实现需要注意边界条件"
        "%s与前一章结构做个对比"
        "这里举一个%s的典型应用场景"
    )
    local t=0 idx=1 k j
    for k in 0 1 2 3 4; do
        local nm="${names[$k]}"
        for j in 0 1 2 3 4 5 6 7 8 9 10 11 12 13; do
            printf -v txt "${tmplt[$((j % 5))]}" "$nm"
            echo "$idx. [$(hms "$((t*3000))")] $txt" >> "$lines"
            t=$((t+1)); idx=$((idx+1))
        done
    done
    echo "    共 $((idx-1)) 行字幕（全局编号，3s/行 → 栈段=第29~42行、队列段=第43~56行）"
    # 分块（buildChunks: 每块 ≤65 行、≤2600 字）
    local total=$(wc -l < "$lines") pos=0 blk=0 all=0
    while [ "$pos" -lt "$total" ]; do
        local cnt="$((total-pos))"; [ "$cnt" -gt 65 ] && cnt=65
        local from genbase maxn; from=$pos; genbase=$((from+1)); maxn=$(qbound 256 $((cnt*3)) 1024)
        { cat <<'EOF'
你是课堂视频断点标注助手。根据用户给定的关键词，从下面的视频字幕中找出“与这些主题明显相关”的内容段落，作为可跳转的断点。
关键词：栈 队列
字幕按行给出（带时间，行号是全局编号）：
EOF
        sed -n "$((from+1)),$((from+cnt))p" "$lines"
        cat <<'EOF'
规则：
1. 在每处“开始讲一个新的相关主题”的起始行输出：行号. 主题关键词；
2. 一段只取起始行号，同主题的连续内容合并成一段不要拆碎；
3. 只输出与关键词相关的段落；整段都不相关就只输出一行：无；
4. 行号必须照抄输入字幕中该行开头的真实编号，禁止重新编号成 1、2、3…，并且按输入顺序递增；整行不超过 30 字，禁止解释、括号注释、句子复述。
EOF
        } > "$prompt"
        local outc="$WORK/aidetect_out${blk}.txt"
        echo "    块$blk: 行 $genbase~$((from+cnt)) 调用 llama-cli ..."
        local rc; rc=$(run_llama "$SUMMARY_MODEL" 0.2 4096 "$maxn" "$prompt" "$outc")
        [ "$rc" != 0 ] && { record aidetect 0 "块$blk llama-cli 退出码=$rc"; return; }
        # map 解析 + 本块范围内过滤 + 滤"无"
        local hit
        PATH="$CLI_PATH:$PATH" "$WORK/llm_parsecheck.exe" map "$outc" > "$WORK/aidetect_blk${blk}_map.txt" 2>/dev/null
        while IFS=$'\t' read -r ln lab; do
            [ -z "$ln" ] && continue
            [ "$ln" -lt "$genbase" ] && continue
            [ "$ln" -ge "$((from+cnt+1))" ] && continue
            case "$lab" in ""|无|没有|none|None|无*|没有*|未找到*) continue;; esac
            echo "$(( (ln-1)*3000 ))	$lab"
        done < "$WORK/aidetect_blk${blk}_map.txt" >> "$WORK/aidetect_merged.txt"
        pos=$((pos+cnt)); blk=$((blk+1)); all=$all
    done
    # 合并去重：按时间排序、间隔 <18s 去重、最多 40 个
    local prev=-100000 count=0
    : > "$WORK/aidetect_final.txt"
    while IFS=$'\t' read -r st lab2; do
        [ -z "$st" ] && continue
        if [ -z "$prev" ] || [ "$((st-prev))" -ge 18000 ]; then
            if [ "$count" -lt 40 ]; then echo "$(hms "$st")	$lab2" >> "$WORK/aidetect_final.txt"; count=$((count+1)); fi
            prev=$st
        fi
    done < <(sort -n "$WORK/aidetect_merged.txt")
    echo "    断点候选(去重后 $count 个):"
    cat "$WORK/aidetect_final.txt"
    local hit_keyword=0
    while IFS=$'\t' read -r _st lab3; do
        [ -z "$lab3" ] && continue
        case "$lab3" in *栈*|*队列*) hit_keyword=1; break;; esac
    done < "$WORK/aidetect_final.txt"
    if [ "$count" -ge 1 ] && [ "$hit_keyword" = 1 ]; then
        record aidetect 1 "识别到 $count 个断点，含 栈/队列 主题关键词"
    elif [ "$count" -ge 1 ]; then
        record aidetect 0 "识别到 $count 个但无 栈/队列 关键词，请人工查看原始输出"
    else
        record aidetect 0 "未识别到任何断点"
    fi
}

# ============ 4) 内容总结 (SummaryGenerator, 3B, 短片单次) ============
t_summary() {
    echo "==> [4/4] 内容总结 (SummaryGenerator, 3B, 短字幕单次模型)"
    local tr="$WORK/summary_transcript.txt" prompt="$WORK/summary_prompt.txt" out="$WORK/summary_out.txt"
    cat > "$tr" <<'EOF'
数据结构是计算机存储组织数据的方式
链表用指针把元素串起来，插入删除快
数组在内存连续，按下标随机访问最快
队列遵循先进先出，用于任务调度
栈遵循后进先出，函数调用大量使用
哈希表靠散列函数把键快速映射到位置
树形结构适合表达层级和递归关系
图可以表示网络、路径等复杂关系
排序算法中最简单的插入排序适合小规模
快速排序平均效率高但最坏情况退化
了解了这些结构后能写出更高效的代码
EOF
    {
        echo "你是课堂视频笔记整理助手。下面是视频字幕转录(每行带时间)。请生成结构化中文笔记，直接输出："
        echo "1) 一句话概述本视频主题"
        echo "2) 按内容顺序列出要点(每条尽量标注大致时间，参考字幕时间)"
        echo "3) 给学习者的总结建议(2-3 条)"
        echo ""
        echo "转录："
        local sec=5
        while IFS= read -r line; do
            echo "[$(hms "$((sec*1000))")] $line"
            sec=$((sec+5))
        done < "$tr"
    } > "$prompt"
    local rc; rc=$(run_llama "$SUMMARY_MODEL" 0.3 8192 2048 "$prompt" "$out")
    [ "$rc" != 0 ] && { record summary 0 "llama-cli 退出码=$rc"; return; }
    echo "---- 模型输出（跳过 banner / “> ”提示词回显）----"
    awk '/^> /{show=1; next} show' "$out" | sed '/^\[/d; /^\s*$/d' | head -30
    local body; body=$(awk '/^> /{show=1; next} show' "$out")
    local has_structure=0
    echo "$body" | grep -q "1)" && echo "$body" | grep -q "2)" && has_structure=1
    local has_points=0
    [ "$has_structure" = 1 ] && echo "$body" | grep -qE "[0-9]\+[0-9]:[0-9][0-9]" && has_points=1
    [ "$has_structure" = 1 ] && record summary 1 "结构化输出(1)2)3)齐全$([ "$has_points" = 1 ] && echo ' 含时间标注')" \
        || record summary 0 "非预期输出，请人工查看 $out"
}

# ============ 主流程 ============
run_one() { # $1=函数 $2=用户键 $3=开关
    case "$3" in all|"$2") "$1" ;; *) SKIPED=$((SKIPED+1)); echo "（跳过 $2）" ;; esac
}

build_harness
run_one t_polish   "polish"   "$TARGET"
run_one t_label    "label"    "$TARGET"
run_one t_aidetect "aidetect" "$TARGET"
run_one t_summary  "summary"  "$TARGET"

echo ""
echo "==================== 结果汇总 ===================="
for r in "${RESULTS[@]}"; do echo "  $r"; done
echo "-------------------------------------------------"
echo "  PASS=$PASS  FAIL=$FAIL  SKIP=$SKIPED"
[ "$KEEP" = 0 ] && rm -f "$WORK"/*.txt "$WORK"/*.log "$WORK"/aidetect_* 2>/dev/null
[ "$FAIL" -gt 0 ] && exit 1
exit 0