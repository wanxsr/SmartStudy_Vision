#!/usr/bin/env bash
# WSL2 Ubuntu-24.04 编译依赖一键安装（Linux 版知映构建环境）
# 用法（Windows 侧）: wsl.exe -d Ubuntu-24.04 -u root -- bash /mnt/d/Project/qt-project/Knowledge_Mapping/tools/wsl_setup_deps.sh
set -e

# 1) APT 源切清华镜像（国内直连 archive.ubuntu.com 慢；只切一次，留备份）
if [ ! -f /etc/apt/sources.list.d/ubuntu.sources.tuna-done ]; then
  cp /etc/apt/sources.list.d/ubuntu.sources /etc/apt/sources.list.d/ubuntu.sources.bak 2>/dev/null || true
  cat > /etc/apt/sources.list.d/ubuntu.sources <<'EOF'
Types: deb
URIs: https://mirrors.tuna.tsinghua.edu.cn/ubuntu/
Suites: noble noble-updates noble-security
Components: main restricted universe multiverse
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOF
  touch /etc/apt/sources.list.d/ubuntu.sources.tuna-done
  echo "[deps] apt 源已切清华镜像"
fi

export DEBIAN_FRONTEND=noninteractive
echo "[deps] apt-get update ..."
apt-get update -y

echo "[deps] apt-get install（编译工具链 + Qt6 + OpenCV + GStreamer 解码器）..."
apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build pkg-config git curl wget unzip xz-utils patchelf file \
  qt6-base-dev qt6-multimedia-dev libgl1-mesa-dev libopencv-dev \
  libqt6sql6-sqlite \
  gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad \
  gstreamer1.0-plugins-ugly gstreamer1.0-libav gstreamer1.0-pulseaudio \
  libpulse0 pulseaudio-utils

echo "=== Qt 版本 ==="
qmake6 --version 2>/dev/null || /usr/lib/qt6/bin/qmake6 --version 2>/dev/null || true
echo "=== OpenCV 版本 ==="
pkg-config --modversion opencv4
echo "=== 可用中文翻译（qt_zh_CN 用） ==="
find /usr/share -name '*zh_CN*.qm' 2>/dev/null | head -5
echo "[deps] DONE"
