#!/usr/bin/env bash
# ===== 本地 LLM 调用链路自测（不依赖 GUI）=====
# 逐条真实跑 llama-cli，再用【从 src 提取的真实解析函数】校验输出：
#   1) 字幕校对  TextPolisher  (1.5B)  关键: 行号全量对齐 + 编辑距离护栏 + 数字/格式护栏
# 用法: bash tools/llm_selftest.sh [all|polish] [--keep]
# 复现自: textpolisher.cpp（本地 1.5B 校对；内容总结/断点已改云端，不再本地自测）
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LLAMA_DIR="$ROOT/tools/llama"
WORK="$ROOT/build/llmselftest"
mkdir -p "$WORK"

POLISH_MODEL="$LLAMA_DIR/qwen2.5-1.5b-instruct-q4_k_m.gguf"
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
3. 专有名词、英文、数字保持原样；中文数字(一/二/三…)与阿拉伯数字(1/2/3…)不得互相转换；不得使用上标/下标等特殊字符（如 ₁₂₃、x²、CO₂），化学式与编号一律写普通字符；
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

# ============ 主流程 ============
run_one() { # $1=函数 $2=用户键 $3=开关
    case "$3" in all|"$2") "$1" ;; *) SKIPED=$((SKIPED+1)); echo "（跳过 $2）" ;; esac
}

build_harness
run_one t_polish   "polish"   "$TARGET"

echo ""
echo "==================== 结果汇总 ===================="
for r in "${RESULTS[@]}"; do echo "  $r"; done
echo "-------------------------------------------------"
echo "  PASS=$PASS  FAIL=$FAIL  SKIP=$SKIPED"
[ "$KEEP" = 0 ] && rm -f "$WORK"/*.txt "$WORK"/*.log "$WORK"/aidetect_* 2>/dev/null
[ "$FAIL" -gt 0 ] && exit 1
exit 0