#!/usr/bin/env bash
# Linux 版知映外部组件获取/构建（在 WSL2 Ubuntu-24.04 内运行）
# 产物统一放 ~/zhiying-externals/，打包脚本 tools/package_linux.sh 从这里取。
#   ffmpeg/   静态 ffmpeg（优先带 arnndn 滤镜，AI 降噪用；都没有则回退 apt 版并告警）
#   sherpa/   sherpa-onnx v1.13.7 linux-x64 共享版（bin+lib，与 Windows 包同版本）
# GitHub 直连不稳，大文件统一走 ghfast.top 代理。
set -e
EXT="$HOME/zhiying-externals"
mkdir -p "$EXT"
PROXY="https://ghfast.top"

echo "[externals] ===== 1/2 ffmpeg 静态版 ====="
if [ ! -x "$EXT/ffmpeg/ffmpeg" ]; then
  mkdir -p "$EXT/ffmpeg-dl" "$EXT/ffmpeg"
  cd "$EXT/ffmpeg-dl"
  # 首选 BtbN GPL 静态构建（含丰富外部库）
  if [ ! -f ff.tar.xz ]; then
    echo "[externals] 下载 BtbN ffmpeg-master-latest-linux64-gpl ..."
    curl -fL --retry 3 -o ff.tar.xz \
      "$PROXY/https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-linux64-gpl.tar.xz"
  fi
  tar -xf ff.tar.xz
  FFBIN=$(find . -maxdepth 2 -type f -name ffmpeg | head -1)
  if [ -n "$FFBIN" ] && "$FFBIN" -hide_banner -filters 2>/dev/null | grep -q arnndn; then
    cp "$FFBIN" "$EXT/ffmpeg/ffmpeg"
    echo "[externals] BtbN ffmpeg 带 arnndn，采用"
  else
    echo "[externals] BtbN 无 arnndn，尝试 johnvansickle 静态版 ..."
    curl -fL --retry 3 -o jv.tar.xz \
      "https://johnvansickle.com/ffmpeg/releases/ffmpeg-release-amd64-static.tar.xz" \
      || curl -fL --retry 3 -o jv.tar.xz \
      "$PROXY/https://github.com/eugeneware/ffmpeg-static/releases/latest/download/ffmpeg-linux-x64"
    tar -xf jv.tar.xz 2>/dev/null || true
    JVBIN=$(find . -maxdepth 2 -type f -name ffmpeg -newer ff.tar.xz 2>/dev/null | head -1)
    [ -z "$JVBIN" ] && JVBIN=$(find . -maxdepth 2 -type f -name ffmpeg | tail -1)
    if [ -n "$JVBIN" ] && "$JVBIN" -hide_banner -filters 2>/dev/null | grep -q arnndn; then
      cp "$JVBIN" "$EXT/ffmpeg/ffmpeg"
      echo "[externals] johnvansickle ffmpeg 带 arnndn，采用"
    else
      echo "[externals][WARN] 静态版都不带 arnndn，回退 apt ffmpeg（AI 降噪档在 Linux 上不可用，标准档可用）"
      apt-get install -y --no-install-recommends ffmpeg
      cp "$(command -v ffmpeg)" "$EXT/ffmpeg/ffmpeg"
    fi
  fi
else
  echo "[externals] ffmpeg 已就绪，跳过"
fi
"$EXT/ffmpeg/ffmpeg" -hide_banner -version | head -1

echo "[externals] ===== 2/2 sherpa-onnx v1.13.7 linux-x64 ====="
if [ ! -x "$EXT/sherpa/bin/sherpa-onnx-offline" ]; then
  mkdir -p "$EXT/sherpa-dl"
  cd "$EXT/sherpa-dl"
  if [ ! -f sherpa.tar.bz2 ]; then
    echo "[externals] 下载 sherpa-onnx-v1.13.7-linux-x64-shared-no-tts ..."
    curl -fL --retry 3 -o sherpa.tar.bz2 \
      "$PROXY/https://github.com/k2-fsa/sherpa-onnx/releases/download/v1.13.7/sherpa-onnx-v1.13.7-linux-x64-shared-no-tts.tar.bz2"
  fi
  tar -xf sherpa.tar.bz2
  SRC=$(find . -maxdepth 1 -type d -name 'sherpa-onnx-v*' | head -1)
  mkdir -p "$EXT/sherpa/bin" "$EXT/sherpa/lib"
  cp -a "$SRC/bin/." "$EXT/sherpa/bin/"
  cp -a "$SRC/lib/." "$EXT/sherpa/lib/" 2>/dev/null || true
else
  echo "[externals] sherpa 已就绪，跳过"
fi
# 校验动态库可解析（官方包通常 RPATH=$ORIGIN；不行就 patchelf 修）
if ! ldd "$EXT/sherpa/bin/sherpa-onnx-offline" | grep -q "not found"; then
  echo "[externals] sherpa 依赖自解析 OK"
else
  echo "[externals] sherpa 缺依赖，patchelf 设 RPATH=\$ORIGIN/../lib"
  patchelf --set-rpath '$ORIGIN/../lib' "$EXT/sherpa/bin/sherpa-onnx-offline"
fi
"$EXT/sherpa/bin/sherpa-onnx-offline" 2>&1 | head -2 || true

echo "[externals] ALL DONE"
