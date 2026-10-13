#!/usr/bin/env bash
# Linux 版知映绿色包打包脚本（在 WSL2 Ubuntu-24.04 内运行）
# 用法（Windows 侧）: wsl.exe -d Ubuntu-24.04 -- bash /mnt/d/.../tools/package_linux.sh
#
# 产物：
#   ~/zhiying-stage/ZhiYing-portable-linux/   绿色包目录（解压即用）
#   <repo>/dist/ZhiYing-portable-linux.tar.gz 压缩包
#
# 布局（与 Windows 绿色包理念一致）：
#   知映                      主程序（build/linux-release 编译产物）
#   run.sh                    启动器：设 LD_LIBRARY_PATH / QT_PLUGIN_PATH
#   lib/                      Qt6/OpenCV/OpenSSL 等动态库（ldd 自动收集）
#   plugins/                  Qt 插件（platforms/sqldrivers/multimedia/...）
#   translations/             qt_zh_CN.qm
#   tools/ffmpeg/bin/ffmpeg   静态 ffmpeg（SilenceDetector::findFfmpeg 内置候选路径）
#   tools/sherpa/             SenseVoice：bin+lib（运行时）+ 模型/tokens
#   tools/llama/              llama-cli + GGUF 模型（1.5B 校对 / 3B）
#   tools/fonts/              思源黑体（OFL）
#   tools/rnnoise/            AI 降噪模型（仅当包内 ffmpeg 支持 arnndn 时打入）
set -e

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="$REPO/build/linux-release"
EXT="$HOME/zhiying-externals"
STAGE_ROOT="$HOME/zhiying-stage"
STAGE="$STAGE_ROOT/ZhiYing-portable-linux"
DIST="$REPO/dist"

[ -x "$BUILD/知映" ] || { echo "[pack] 未找到 $BUILD/知映，请先编译"; exit 1; }
for tool in "$EXT/ffmpeg/ffmpeg" "$EXT/sherpa/bin/sherpa-onnx-offline" "$EXT/llama/llama-cli"; do
  [ -x "$tool" ] || { echo "[pack] 缺外部组件 $tool，请先跑 tools/fetch_linux_externals.sh"; exit 1; }
done

echo "[pack] 1/8 准备 staging ..."
rm -rf "$STAGE"
mkdir -p "$STAGE"/{lib,plugins,translations,tools/ffmpeg/bin,tools/llama,tools/rnnoise}
cp "$BUILD/知映" "$STAGE/知映"

echo "[pack] 2/8 拷贝 Qt 插件 ..."
QT_PLUGINS=/usr/lib/x86_64-linux-gnu/qt6/plugins
for cat in platforms platforminputcontexts platformthemes imageformats \
           sqldrivers multimedia tls xcbglintegrations networkinformation iconengines styles; do
  [ -d "$QT_PLUGINS/$cat" ] && cp -a "$QT_PLUGINS/$cat" "$STAGE/plugins/"
done
# sqldrivers 只留 sqlite（HistoryStore 用），其余瘦身后保持包小
find "$STAGE/plugins/sqldrivers" -type f ! -name '*sqlite*' -delete 2>/dev/null || true

echo "[pack] 3/8 ldd 收集动态库（Qt/OpenCV/ssl/icu 等）..."
# 排除规则：glibc 核心 + 桌面必有栈（X11/GL/GLib/GStreamer/音频/字体光栅化）不打包，
# 错误排除会运行失败、错误打包几乎无害——所以只排「目标机一定有且必须匹配宿主」的库。
collect_deps() {
  local libdir="$1" added round elf dep base
  for round in 1 2 3 4 5; do
    added=0
    while IFS= read -r elf; do
      while IFS= read -r dep; do
        [ -f "$dep" ] || continue
        base=$(basename "$dep")
        case "$base" in
          # glibc 核心（目标机必有）
          linux-vdso*|ld-linux*|libc.so*|libm.so*|libpthread*|libdl*|librt.so*|\
          libresolv*|libthread_db*|libnss_*|libanl*|libBrokenLocale*) continue ;;
          # 显示/图形宿主栈（须匹配目标机的 X/Wayland/GL）
          libX*|libxcb*|libxkb*|libwayland*|libdrm*|libgbm*|libGL*|libEGL*|\
          libOpenGL*|libGLES*|libglapi*|libICE*|libSM*|libxshmfence*|libxxf86vm*) continue ;;
          # GLib/DBus/systemd 栈（桌面必有）
          libglib-2*|libgobject*|libgio*|libgmodule*|libdbus-1*|libsystemd*|\
          libudev*|libgudev*|libselinux*|libmount*|libblkid*|libffi*|\
          libpcre2-8*|libpcre2-posix*|libpcre.so*|libpcre16*) continue ;;
          # 注意：libpcre2-16（QtCore 直接依赖）不在排除名单，会打进包——
          # 目标机不一定装 libpcre2-16-0，glib 只拉 8 版
          # 音频/GStreamer 栈（桌面必有；解码器插件由目标机 gstreamer 提供）
          libasound*|libpulse*|libgstreamer*|libgst*|liborc*|libgraphene*|\
          libcairo*|libpango*|libgdk*|libgtk*|libatk*|libatspi*) continue ;;
          # 字体/图像光栅化（桌面必有）
          libfontconfig*|libfreetype*|libharfbuzz*|libpng*|libjpeg*|libtiff*|\
          libwebp*|libopenjp*|libjbig*|libLerc*|libdeflate*|libgif*) continue ;;
          # 通用压缩库（必有）
          libz.so*|libbz2*|liblzma*|libzstd*|liblz4*|libxml2*|libbrotli*) continue ;;
        esac
        [ -e "$libdir/$base" ] && continue
        cp -L "$dep" "$libdir/$base" && { added=$((added+1)); echo "  + $base"; }
      done < <(ldd "$elf" 2>/dev/null | awk '$2=="=>"{print $3}')
    done < <(find "$STAGE/知映" "$STAGE/lib" "$STAGE/plugins" -type f -exec file {} \; 2>/dev/null \
             | grep ': *ELF ' | cut -d: -f1)
    [ "$added" -eq 0 ] && break
  done
}
collect_deps "$STAGE/lib"
# 未解析依赖检查（排除名单内的不算）
MISSING=$(find "$STAGE/知映" "$STAGE/lib" "$STAGE/plugins" -type f -exec file {} \; 2>/dev/null \
  | grep ': *ELF ' | cut -d: -f1 | xargs -r -n1 ldd 2>/dev/null \
  | grep 'not found' | sort -u || true)
[ -n "$MISSING" ] && { echo "[pack][WARN] 存在未解析依赖（多半在排除名单之外，需人工确认）:"; echo "$MISSING"; }

echo "[pack] 4/8 外部工具：ffmpeg / sherpa-onnx / llama-cli ..."
cp "$EXT/ffmpeg/ffmpeg" "$STAGE/tools/ffmpeg/bin/ffmpeg"
mkdir -p "$STAGE/tools/sherpa/bin" "$STAGE/tools/sherpa/lib"
cp -a "$EXT/sherpa/bin/." "$STAGE/tools/sherpa/bin/"
cp -a "$EXT/sherpa/lib/." "$STAGE/tools/sherpa/lib/"
cp "$EXT/llama/llama-cli" "$STAGE/tools/llama/llama-cli"

echo "[pack] 5/8 模型与数据文件 ..."
# SenseVoice 模型（跨平台直接复用 Windows 侧下载的同一份）
cp "$REPO/tools/sherpa/model.int8.onnx" "$STAGE/tools/sherpa/"
cp "$REPO/tools/sherpa/tokens.txt" "$STAGE/tools/sherpa/"
# GGUF：只带 1.5B（校对）与 3B；跳过损坏的 Qwen3-4B 与已弃用的 7B（文件名小写）
shopt -s nullglob
for g in "$REPO"/tools/llama/*.gguf; do
  n=$(basename "$g" | tr 'A-Z' 'a-z')
  case "$n" in
    *qwen2.5-1.5b*|*qwen2.5-3b*) cp "$g" "$STAGE/tools/llama/"; echo "  + $(basename "$g")" ;;
    *) echo "  - 跳过 $(basename "$g")" ;;
  esac
done
# 字体（OFL 可分发）
cp -r "$REPO/tools/fonts" "$STAGE/tools/fonts"
# AI 降噪模型：仅当包内 ffmpeg 支持 arnndn 时打入；否则不拷（DenoisePreset 找不到
# 模型会自动回退标准 afftdn 档，功能不中断）
if "$STAGE/tools/ffmpeg/bin/ffmpeg" -hide_banner -filters 2>/dev/null | grep -q arnndn; then
  cp "$REPO/tools/rnnoise/sh.rnnn" "$STAGE/tools/rnnoise/"
  echo "  + rnnoise 模型（ffmpeg 支持 arnndn，AI 降噪可用）"
else
  echo "  - rnnoise 模型未打入（ffmpeg 无 arnndn，Linux 上 AI 降噪自动回退标准档）"
fi

echo "[pack] 6/8 中文翻译 ..."
# 系统无 Qt6 翻译包时，回退拷 Windows 侧 Qt 安装目录的 qt_zh_CN.qm（高版本翻译用于低版本只多不少）
for cand in /usr/share/qt6/translations/qt_zh_CN.qm \
            /mnt/c/Qt/6.8.3/mingw_64/translations/qt_zh_CN.qm \
            /mnt/c/Qt/*/mingw_64/translations/qt_zh_CN.qm; do
  [ -f "$cand" ] && { cp "$cand" "$STAGE/translations/qt_zh_CN.qm"; break; }
done
[ -f "$STAGE/translations/qt_zh_CN.qm" ] || echo "[pack][WARN] 未找到 qt_zh_CN.qm，系统对话框将是英文"

echo "[pack] 7/8 启动器与说明 ..."
cat > "$STAGE/run.sh" <<'EOF'
#!/usr/bin/env bash
# 知映 绿色包启动器（Linux）
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="$DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$DIR/plugins${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
# 包内自带 ffmpeg 后端插件+libav 解码库，播放不依赖系统 GStreamer 解码器
if [ -f "$DIR/plugins/multimedia/libffmpegmediaplugin.so" ]; then
  export QT_MEDIA_BACKEND=ffmpeg
fi
exec "$DIR/知映" "$@"
EOF
chmod +x "$STAGE/run.sh"
cat > "$STAGE/使用说明-Linux.txt" <<'EOF'
知映 Knowledge Mapping — Linux 绿色包
======================================

快速开始
  1. 解压本目录到任意位置（不要放系统只读路径）
  2. 终端执行:  chmod +x run.sh && ./run.sh
     （或直接运行目录内「知映」，但需自设 LD_LIBRARY_PATH/QT_PLUGIN_PATH，建议用 run.sh）

字幕识别 / AI 校对 / AI 断点
  - SenseVoice 识别、llama.cpp 校对（Qwen2.5-1.5B）、3B 模型均已内置，开箱即用。
  - 内容总结 / AI 自动断点走智谱免费 API（glm-4-flash）：
    设置 → 在线 API → 粘贴 API Key（https://open.bigmodel.cn 免费注册）。

可能需要的系统组件（主流桌面发行版一般已带）
  - 视频解码（含 HEVC/H.265）：包内已自带 ffmpeg 后端与解码库，开箱即播；
    若在某些系统上仍无法播放，可安装系统解码器兜底：
      sudo apt install gstreamer1.0-libav gstreamer1.0-plugins-bad
  - Wayland 会话自动走 XWayland（包内只带 xcb 平台插件）。

数据存放位置（与 Windows 版互相独立）
  - 设置/字幕成稿/断点/历史: ~/.config/SmartStudyVision/ 与 ~/.local/share/SmartStudy_Vision/
  - 生成中音频缓存: 系统临时目录

开源组件
  - Qt 6.4.2 (LGPLv3) / OpenCV 4.6 (Apache 2.0) / FFmpeg (GPL, 静态构建)
  - sherpa-onnx 1.13.7 (Apache 2.0) / llama.cpp (MIT) / SenseVoice-small (Apache 2.0)
  - Qwen2.5 1.5B/3B GGUF (Apache 2.0) / 思源黑体 (SIL OFL 1.1)
EOF

echo "[pack] 8/8 离线自检 + 压缩 ..."
# 离线平台空跑 6 秒：能活说明库/插件齐了（正常会被 timeout 杀掉，退出码 124）
QT_QPA_PLATFORM=offscreen LD_LIBRARY_PATH="$STAGE/lib" QT_PLUGIN_PATH="$STAGE/plugins" \
  timeout 6 "$STAGE/知映" >/dev/null 2>&1 && RC=0 || RC=$?
[ "$RC" = 124 ] || [ "$RC" = 0 ] && echo "[pack] 自检通过（offscreen 空跑存活）" \
  || { echo "[pack][WARN] offscreen 空跑退出码 $RC，可能有库缺失"; }
mkdir -p "$DIST"
tar -czf "$DIST/ZhiYing-portable-linux.tar.gz" -C "$STAGE_ROOT" ZhiYing-portable-linux
echo "[pack] 完成:"
du -sh "$STAGE"
ls -lh "$DIST/ZhiYing-portable-linux.tar.gz"
