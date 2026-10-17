#!/usr/bin/env bash
# ===== AI 画质工具链下载（realesrgan-ncnn-vulkan 超分 / rife-ncnn-vulkan 插帧）=====
# 两包均为 ncnn-vulkan 预编译（独立 exe+模型，无需 Python/运行时安装），共约 170MB。
# 落位：tools/realesrgan/ 与 tools/rife/（.gitignore 已排除，换机重跑本脚本即可）。
# GitHub 直连不稳：按 ghfast.top → gh-proxy.com → ghproxy.net → mirror.ghproxy.com → 直连
# 依次尝试（与 download_llm_models.sh 同一套代理链约定）。
# 用法: bash tools/download_quality_ai_tools.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

fetch() { # fetch <输出zip> <github完整URL>
    local out="$1" url="$2" base
    for base in "https://ghfast.top/" "https://gh-proxy.com/" "https://ghproxy.net/" "https://mirror.ghproxy.com/" ""; do
        echo "==> 尝试 ${base:-直连}"
        if curl -sL --fail --connect-timeout 12 --max-time 900 -o "$out" "${base}${url}"; then
            return 0
        fi
    done
    return 1
}

if [ ! -x "$ROOT/tools/realesrgan/realesrgan-ncnn-vulkan.exe" ]; then
    echo "==> 下载 realesrgan-ncnn-vulkan（超分）..."
    if fetch "$ROOT/tools/_dl/realesrgan.zip" \
        "https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip"; then
        mkdir -p "$ROOT/tools/realesrgan"
        unzip -oq "$ROOT/tools/_dl/realesrgan.zip" -d "$ROOT/tools/realesrgan"
        echo "    完成：tools/realesrgan"
    else
        echo "[失败] realesrgan 下载失败，请检查网络或手动下载解压到 tools/realesrgan"
    fi
else
    echo "==> realesrgan 已存在，跳过"
fi

if [ ! -x "$ROOT/tools/rife/rife-ncnn-vulkan.exe" ]; then
    echo "==> 下载 rife-ncnn-vulkan（插帧）..."
    if fetch "$ROOT/tools/_dl/rife.zip" \
        "https://github.com/nihui/rife-ncnn-vulkan/releases/download/20221029/rife-ncnn-vulkan-20221029-windows.zip"; then
        mkdir -p "$ROOT/tools/rife"
        unzip -oq "$ROOT/tools/_dl/rife.zip" -d "$ROOT/tools/rife"
        # 包内有一层目录：展平到 tools/rife（exe 与模型目录同级）
        if [ ! -x "$ROOT/tools/rife/rife-ncnn-vulkan.exe" ]; then
            inner="$(find "$ROOT/tools/rife" -maxdepth 2 -name rife-ncnn-vulkan.exe -exec dirname {} \; | head -1)"
            [ -n "$inner" ] && cp -rn "$inner"/* "$ROOT/tools/rife/"
        fi
        echo "    完成：tools/rife"
    else
        echo "[失败] rife 下载失败，请检查网络或手动下载解压到 tools/rife"
    fi
else
    echo "==> rife 已存在，跳过"
fi

echo "==> 校验："
[ -x "$ROOT/tools/realesrgan/realesrgan-ncnn-vulkan.exe" ] && echo "  realesrgan OK" || echo "  realesrgan 缺失"
[ -x "$ROOT/tools/rife/rife-ncnn-vulkan.exe" ] && echo "  rife OK" || echo "  rife 缺失"
