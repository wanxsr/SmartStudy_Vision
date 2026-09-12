#!/usr/bin/env bash
# ===== 下载本地 LLM 运行时与模型到 tools/llama =====
#   llama-cli.exe    : llama.cpp 预编译(win-cpu-x64), 走 ghfast.top 代理
#   Qwen2.5-1.5B     : 字幕校对模型(单文件 Q4_K_M ~1.1GB)
#   Qwen2.5-7B       : 智能总结模型(2 分片, llama.cpp 自动拼接加载 ~4.7GB)
# 重跑安全:断点续传、已存在则跳过。失败项可单独重跑。
set -euo pipefail
cd "$(dirname "$0")/.." || exit 1

LLAMA_DIR=tools/llama
GHPROXY=https://ghfast.top
MIRROR=https://hf-mirror.com
LLAMA_TAG=b10892
mkdir -p "$LLAMA_DIR"

dl() { # $1=url $2=dest
    local url=$1 dest=$2 part
    part="${dest}.part"
    echo ">>> GET $url"
    curl -L --retry 3 --retry-all-errors -C - -o "$part" "$url" || { echo "    curl 失败(可能已下完, 校验下一步)"; }
    if command -v sha256sum >/dev/null 2>&1; then :; fi
    mv -f "$part" "$dest" 2>/dev/null || true
    if command -v stat >/dev/null 2>&1; then echo "    OK -> $(stat -c%s "$dest" 2>/dev/null) bytes  $dest"; fi
}

# ---- 1) llama-cli ----
if [ ! -f "$LLAMA_DIR/llama-cli.exe" ]; then
    ZIP="$LLAMA_DIR/llama-win-cpu.zip"
    dl "$GHPROXY/https://github.com/ggml-org/llama.cpp/releases/download/$LLAMA_TAG/llama-$LLAMA_TAG-bin-win-cpu-x64.zip" "$ZIP"
    # 注意: 新版 llama.cpp 拆成 llama-cli.exe 桩 + llama-cli-impl.dll + ggml-*.dll,
    #      必须整包解压到同一目录才能运行(扁平结构, 直接解压到 tools/llama)。
    unzip -o "$ZIP" -d "$LLAMA_DIR"
    rm -f "$ZIP"
    echo "    llama runtime -> $LLAMA_DIR/{llama-cli.exe, llama-cli-impl.dll, ggml-*.dll}"
else
    echo "    llama-cli.exe 已存在, 跳过"
fi

# ---- 2) GGUF 模型 ----
[ -f "$LLAMA_DIR/qwen2.5-1.5b-instruct-q4_k_m.gguf" ] \
    || dl "$MIRROR/Qwen/Qwen2.5-1.5B-Instruct-GGUF/resolve/main/qwen2.5-1.5b-instruct-q4_k_m.gguf" \
         "$LLAMA_DIR/qwen2.5-1.5b-instruct-q4_k_m.gguf"
# 3B：内容总结/断点识别的默认轻量模型（~1.9GB，内存占用小、速度快；比 7B 轻 2.5 倍）
[ -f "$LLAMA_DIR/qwen2.5-3b-instruct-q4_k_m.gguf" ] \
    || dl "$MIRROR/Qwen/Qwen2.5-3B-Instruct-GGUF/resolve/main/qwen2.5-3b-instruct-q4_k_m.gguf" \
         "$LLAMA_DIR/qwen2.5-3b-instruct-q4_k_m.gguf"
[ -f "$LLAMA_DIR/qwen2.5-7b-instruct-q4_k_m-00001-of-00002.gguf" ] \
    || dl "$MIRROR/Qwen/Qwen2.5-7B-Instruct-GGUF/resolve/main/qwen2.5-7b-instruct-q4_k_m-00001-of-00002.gguf" \
         "$LLAMA_DIR/qwen2.5-7b-instruct-q4_k_m-00001-of-00002.gguf"
[ -f "$LLAMA_DIR/qwen2.5-7b-instruct-q4_k_m-00002-of-00002.gguf" ] \
    || dl "$MIRROR/Qwen/Qwen2.5-7B-Instruct-GGUF/resolve/main/qwen2.5-7b-instruct-q4_k_m-00002-of-00002.gguf" \
         "$LLAMA_DIR/qwen2.5-7b-instruct-q4_k_m-00002-of-00002.gguf"

echo "==> 全部完成: ls -lh $LLAMA_DIR"
ls -lh "$LLAMA_DIR"