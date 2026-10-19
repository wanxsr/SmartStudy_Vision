#!/usr/bin/env bash
# ===== AI 自动断点 / 断点命名 真实 API 往返校验 =====
# 用 App 里那份真实提示词构造函数生成请求体（buildFindPrompt / buildLabelPrompt），打真实 GLM，
# 再把响应喂回"行号. 标签"解析约定，确认自动断点与本地断点命名两条线都可用。
# Key 从 App 自己的设置里读（HKCU\Software\ZhiYing\ZhiYing\llm），只用于本次请求、不落盘。
# 用法: bash tools/clip_livecheck.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/cliplive"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

read_reg() { # $1=值名（须 MSYS_NO_PATHCONV=1 + 单斜杠 /v，否则 Git Bash 会把 /v 当路径转换）
    MSYS_NO_PATHCONV=1 reg query "HKCU\\Software\\ZhiYing\\ZhiYing\\llm" /v "$1" 2>/dev/null \
        | grep -i "REG_SZ" | sed -E 's/.*REG_SZ[[:space:]]+//' | tr -d '\r\n'
}
KEY="$(read_reg apiKey)"
API_BASE="$(read_reg apiBase)"
MODEL="$(read_reg apiModel)"
[ -z "$MODEL" ] && MODEL="glm-4-flash-250414"

if [ -z "$KEY" ]; then
    echo "[跳过] 未读到 API Key（App 设置→在线 API 里没配）。"
    exit 0
fi
if [ -z "$API_BASE" ]; then
    ENDPOINT="https://open.bigmodel.cn/api/paas/v4/chat/completions"
elif [[ "$API_BASE" == *chat/completions* ]]; then
    ENDPOINT="$API_BASE"
elif [[ "$API_BASE" == */ ]]; then
    ENDPOINT="${API_BASE}chat/completions"
else
    ENDPOINT="$API_BASE/chat/completions"
fi
echo "==> 端点 $ENDPOINT  模型 $MODEL  Key ${KEY:0:4}****${KEY: -4}"

bash "$ROOT/tools/tests/gen_clip_prompts.sh" "$ROOT/tools/tests/clip_prompts_inline.h" || exit 1
echo "==> 编译 livecheck ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui \
    -I"$ROOT/tools/tests" -I"$ROOT/src/subtitle" \
    "$ROOT/tools/tests/clip_livecheck_main.cpp" -o "$WORK/clip_livecheck.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

rc_all=0
for MODE in find label; do
    echo ""
    echo "========== $MODE =========="
    PATH="$CLI_PATH:$PATH" "$WORK/clip_livecheck.exe" "$MODE" > "$WORK/req_$MODE.json" || exit 1
    echo "==> 请求体 $(wc -c < "$WORK/req_$MODE.json") 字节，发起真实请求 ..."
    START=$(date +%s%N)
    HTTP=$(curl -sS -o "$WORK/resp_$MODE.json" -w '%{http_code}' \
        -X POST "$ENDPOINT" \
        -H 'Content-Type: application/json' \
        -H "Authorization: Bearer $KEY" \
        --max-time 120 \
        --data-binary "@$WORK/req_$MODE.json")
    MS=$(( ($(date +%s%N) - START) / 1000000 ))
    echo "==> HTTP $HTTP，耗时 ${MS}ms"
    if [ "$HTTP" != "200" ]; then
        echo "[失败] 响应体:"; head -c 800 "$WORK/resp_$MODE.json"; echo
        rc_all=1
        continue
    fi
    PATH="$CLI_PATH:$PATH" "$WORK/clip_livecheck.exe" parse "$WORK/resp_$MODE.json" "$MODE" || rc_all=1
done

echo ""
[ "$rc_all" = 0 ] && echo "==> find/label 两条线通过" || echo "==> find/label 有失败项"

# ---------- 多段路径：长视频必须覆盖全片，而不是只切开头 ----------
echo ""
echo "========== chunks（长视频多段 + 关注点引导） =========="
rm -f "$WORK"/chunk_*.json "$WORK"/resp_chunk_*.json
PATH="$CLI_PATH:$PATH" "$WORK/clip_livecheck.exe" chunks "$WORK" || exit 1
NCHUNK=$(ls "$WORK"/chunk_*.json 2>/dev/null | wc -l)
echo "切出 $NCHUNK 段请求，逐段发出（带「栈 队列」关注点引导）..."
while read -r IDX SHARE; do
    [ -z "$IDX" ] && continue
    F="$WORK/chunk_$(printf '%02d' "$IDX").json"
    HTTP=$(curl -sS -o "$WORK/resp_chunk_$(printf '%02d' "$IDX").json" -w '%{http_code}' \
        -X POST "$ENDPOINT" -H 'Content-Type: application/json' \
        -H "Authorization: Bearer $KEY" --max-time 120 --data-binary "@$F")
    echo "  段 $IDX（配额 $SHARE 个）→ HTTP $HTTP"
    if [ "$HTTP" != "200" ]; then
        rc_all=1; head -c 300 "$WORK/resp_chunk_$(printf '%02d' "$IDX").json"; echo
    fi
done < "$WORK/chunks.meta"

echo ""
PATH="$CLI_PATH:$PATH" "$WORK/clip_livecheck.exe" merge "$WORK" || rc_all=1

echo ""
[ "$rc_all" = 0 ] && echo "==> 三条线全部通过（原始响应留档：$WORK/resp_*.json）" \
                  || echo "==> 有失败项，见上"
exit $rc_all
