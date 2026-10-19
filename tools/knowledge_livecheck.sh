#!/usr/bin/env bash
# ===== 知识点抽取真实 API 往返校验 =====
# 用 App 里那份真实提示词构造请求（buildPrompt），打一次真实 GLM，
# 再把响应喂回真实解析器（parsePoints），确认「行号. 知识点 | 别名」约定成立。
# Key 从 App 自己的设置里读（HKCU\Software\ZhiYing\ZhiYing\llm），只用于本次请求、不落盘。
# 用法: bash tools/knowledge_livecheck.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/knowledgelive"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
mkdir -p "$WORK"

# ---------- 读设置（Key 打码显示） ----------
# 注意: 必须 MSYS_NO_PATHCONV=1 + 单斜杠 /v —— 否则 Git Bash 会把 /v 当路径转换掉
read_reg() { # $1=值名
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
# 端点补全：与 LlmUtils::onlineChatEndpoint 同规则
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

# ---------- 编译（复用与离线自测同一份抽取函数） ----------
bash "$ROOT/tools/tests/gen_knowledge_parsers.sh" "$ROOT/tools/tests/knowledge_parsers_inline.h" || exit 1
echo "==> 编译 livecheck ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I"$ROOT/tools/tests" \
    "$ROOT/tools/tests/knowledge_livecheck_main.cpp" -o "$WORK/knowledge_livecheck.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

# ---------- 构造请求体并发送 ----------
PATH="$CLI_PATH:$PATH" "$WORK/knowledge_livecheck.exe" body > "$WORK/request.json" || exit 1
echo "==> 请求体 $(wc -c < "$WORK/request.json") 字节，发起真实请求 ..."
START=$(date +%s%N)
HTTP=$(curl -sS -o "$WORK/response.json" -w '%{http_code}' \
    -X POST "$ENDPOINT" \
    -H 'Content-Type: application/json' \
    -H "Authorization: Bearer $KEY" \
    --max-time 120 \
    --data-binary "@$WORK/request.json")
MS=$(( ($(date +%s%N) - START) / 1000000 ))
echo "==> HTTP $HTTP，耗时 ${MS}ms"

if [ "$HTTP" != "200" ]; then
    echo "[失败] 响应体:"; head -c 800 "$WORK/response.json"; echo
    exit 1
fi

# ---------- 用真实解析器校验响应 ----------
PATH="$CLI_PATH:$PATH" "$WORK/knowledge_livecheck.exe" parse "$WORK/response.json"
rc=$?
[ "$rc" = 0 ] && echo "==> 通过：模型输出可按约定解析成知识点" \
              || echo "==> 失败：模型输出无法解析出知识点（需调提示词）"
echo "（原始响应留档：$WORK/response.json）"
exit $rc
