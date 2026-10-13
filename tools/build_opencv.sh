#!/usr/bin/env bash
# ===== 编译精简 OpenCV（一次性；产物 tools/opencv/，不入 git，本脚本可重建）=====
# 编 core+imgproc（CLAHE/双边滤波/锐化全在 imgproc）。
# 不用 world 单 DLL：OpenCV 4.10 的 world CMakeList 硬引用 imgcodecs/highgui 的配置函数，
# 不编它们就报 Unknown command "ocv_imgcodecs_configure_target"/"ocv_highgui_configure_target"。
# 直接出 core+imgproc 两个 DLL，合计约 10MB，比 world 更小。
# 用 Qt 自带 MinGW13.1 工具链（官方预编译 OpenCV 只有 MSVC 版，ABI 不通用，必须自编）。
# 用法: bash tools/build_opencv.sh [版本号，默认 4.10.0]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VER="${1:-4.10.0}"
OUT="$ROOT/tools/opencv"
WORK="$ROOT/build/opencv-work"
SRC="$ROOT/build/opencv-$VER"
TOOLCHAIN="/c/Qt/Tools/CMake_64/bin:/c/Qt/Tools/Ninja:/c/Qt/Tools/mingw1310_64/bin"
# GitHub 直连不稳，按速度实测依次尝试多个镜像（gh-proxy.com 最快，11MB/s；ghfast.top 常掉到 10KB/s）
MIRRORS=(
    "https://gh-proxy.com/https://github.com/opencv/opencv/archive/refs/tags/${VER}.zip"
    "https://ghfast.top/https://github.com/opencv/opencv/archive/refs/tags/${VER}.zip"
    "https://sourceforge.net/projects/opencvlibrary/files/opencv-win/${VER}/opencv-${VER}.zip/download"
)

export PATH="$TOOLCHAIN:$PATH"
command -v cmake >/dev/null || { echo "[FATAL] 找不到 cmake（$TOOLCHAIN）"; exit 1; }
command -v g++ >/dev/null || { echo "[FATAL] 找不到 g++"; exit 1; }

mkdir -p "$WORK"

if [ ! -d "$SRC" ]; then
    echo "==> 下载 OpenCV $VER 源码 ..."
    ok=0
    for u in "${MIRRORS[@]}"; do
        echo "  尝试 $u"
        if curl -L --fail --retry 2 --max-time 600 -o "$WORK/opencv.zip" "$u"; then
            ok=1
            break
        fi
        echo "  该镜像失败，换下一个"
    done
    [ "$ok" = 1 ] || { echo "[FATAL] 所有镜像均下载失败"; exit 1; }
    echo "==> 解压 ..."
    unzip -q "$WORK/opencv.zip" -d "$ROOT/build" \
        || { echo "[FATAL] 解压失败"; exit 1; }
fi

echo "==> 配置（core+imgproc → world 单 DLL）..."
cmake -S "$SRC" -B "$WORK/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$OUT" \
    -DBUILD_LIST=core,imgproc \
    -DBUILD_opencv_world=OFF \
    -DBUILD_SHARED_LIBS=ON \
    -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_EXAMPLES=OFF \
    -DBUILD_DOCS=OFF -DBUILD_opencv_apps=OFF -DBUILD_JAVA=OFF -DBUILD_opencv_python3=OFF \
    -DWITH_QT=OFF -DWITH_GTK=OFF -DWITH_FFMPEG=OFF -DWITH_MSMF=OFF -DWITH_DSHOW=OFF \
    -DWITH_IPP=OFF -DWITH_ITT=OFF -DWITH_OPENCL=OFF -DWITH_PROTOBUF=OFF -DWITH_ADE=OFF \
    -DWITH_TIFF=OFF -DWITH_WEBP=OFF -DWITH_OPENEXR=OFF -DWITH_JASPER=OFF -DWITH_QUIRC=OFF \
    2>&1 | tail -5 || { echo "[FATAL] cmake 配置失败"; exit 1; }

echo "==> 编译 + 安装（MinGW 全核，约 5~15 分钟）..."
cmake --build "$WORK/build" --target install/strip 2>/dev/null || cmake --build "$WORK/build" --target install 2>&1 | tail -8 \
    || { echo "[FATAL] 编译失败"; exit 1; }

echo "==> 产物："
find "$OUT" -name "*.dll" -o -name "*.a" | head
echo "==> 完成。CMake 会从 tools/opencv 自动 find_package(OpenCV)。"
