#!/usr/bin/env bash
# ===== 便携 Python 环境搭建（一次性；产物 tools/python/ 不入 git，随包分发）=====
# 赛题"代码与绘图脚本生成"的执行底座：embeddable Python + 离线 matplotlib/numpy。
# 设计（2026-11-14 用户拍板）：便携 Python 而非 WSL——比赛机断网可控、随包分发。
#   1) 下载 python-3.12.8 embed-amd64（~11MB，python.org）
#   2) WSL pip download 离线轮子（--platform win_amd64，含二进制 numpy/matplotlib）
#   3) whl 全部解压进 Lib/site-packages（embed 无 pip，whl 即 zip 解压即用）
#   4) 改 python312._pth 开 site-packages + import site
#   5) 冒烟：import matplotlib 出图一张
# 用法: bash tools/setup_portable_python.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PYDIR="$ROOT/tools/python"
WHEELS="$PYDIR/wheels"
VER=3.12.8
mkdir -p "$PYDIR" "$WHEELS"

# ---- 1) embed zip ----
if [ ! -f "$PYDIR/python.exe" ]; then
    echo "==> 下载 Python $VER embeddable（amd64）..."
    ZIP="$PYDIR/embed.zip"
    curl -sL --max-time 300 "https://www.python.org/ftp/python/$VER/python-$VER-embed-amd64.zip" -o "$ZIP"
    [ -f "$ZIP" ] && [ "$(stat -c%s "$ZIP")" -gt 5000000 ] || { echo "[FATAL] embed 下载失败"; exit 1; }
    cd "$PYDIR" && unzip -qo "$ZIP" && rm -f "$ZIP" && cd "$ROOT"
fi
[ -f "$PYDIR/python.exe" ] || { echo "[FATAL] python.exe 未就位"; exit 1; }

# ---- 2) 离线轮子（WSL pip download，win 平台；cd 进 /mnt/d 目标防落 WSL home）----
WIN_WHEELS_MNT=$(cygpath -m "$WHEELS" 2>/dev/null | sed 's|^C:|/mnt/c|; s|^D:|/mnt/d|' || echo "")
if [ -z "$(ls "$WHEELS"/*.whl 2>/dev/null)" ]; then
    echo "==> WSL 侧下载 win_amd64 轮子（matplotlib/numpy 及依赖）..."
    wsl.exe -e bash -lc "cd '/mnt/d/Project/qt-project/Knowledge_Mapping/tools/python/wheels' && python3 -m pip download matplotlib --platform win_amd64 --only-binary=:all: --python-version 3.12 -d . 2>&1 | tail -3" || { echo "[FATAL] 轮子下载失败"; exit 1; }
    # 上次运行可能把轮子落在 WSL home（旧脚本 bug）：有就拷回来
    wsl.exe -e bash -lc "cp ~/*.whl '/mnt/d/Project/qt-project/Knowledge_Mapping/tools/python/wheels/' 2>/dev/null" || true
fi
N=$(ls "$WHEELS"/*.whl 2>/dev/null | wc -l)
[ "$N" -ge 10 ] || { echo "[FATAL] 轮子数量异常（$N）"; exit 1; }
echo "==> 轮子 $N 个"

# ---- 3) 解压全部 whl 到 site-packages ----
SP="$PYDIR/Lib/site-packages"
mkdir -p "$SP"
for w in "$WHEELS"/*.whl; do
    unzip -qo "$w" -d "$SP"
done
echo "==> site-packages 就绪"

# ---- 4) _pth 开 site-packages ----
PTH=$(ls "$PYDIR"/python3*._pth 2>/dev/null | head -1)
[ -f "$PTH" ] || { echo "[FATAL] 找不到 ._pth"; exit 1; }
cat > "$PTH" <<EOF
python312.zip
.
Lib/site-packages
import site
EOF

# ---- 5) 冒烟：导入 + 出图 ----
echo "==> 冒烟（import matplotlib + 出图）..."
cat > "$PYDIR/_smoke.py" <<'EOF'
import matplotlib
matplotlib.use("Agg")
from matplotlib import font_manager
font_manager.fontManager.addfont(r"D:\Project\qt-project\Knowledge_Mapping\tools\fonts\NotoSansCJKsc-Regular.otf")
matplotlib.rcParams["font.family"] = "Noto Sans CJK SC"
import matplotlib.pyplot as plt
fig, ax = plt.subplots(figsize=(4, 3))
ax.bar(["中文A", "B", "C"], [3, 5, 2])
ax.set_title("便携 Python 冒烟")
fig.savefig(r"D:\Project\qt-project\Knowledge_Mapping\build\py_smoke.png", dpi=110)
print("SMOKE_PLOT_OK")
EOF
"$PYDIR/python.exe" "$PYDIR/_smoke.py"
rc=$?
rm -f "$PYDIR/_smoke.py"
[ $rc -eq 0 ] && echo "==> 便携 Python 就绪：$PYDIR" || echo "[FATAL] 冒烟失败（rc=$rc）"
exit $rc
