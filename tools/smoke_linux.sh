#!/usr/bin/env bash
# Linux 绿色包冒烟测试（在 WSL2 内运行）
# 用法: wsl.exe -d Ubuntu-24.04 -- bash /mnt/d/.../tools/smoke_linux.sh
# 项目：①包内 ffmpeg 生成 HEVC 测试视频 ②Qt ffmpeg 后端解码 HEVC 探针
#       ③包内 sherpa-onnx 引擎加载 ④run.sh 真窗口（WSLg）启动存活
set -e
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
STAGE="$HOME/zhiying-stage/ZhiYing-portable-linux"
[ -d "$STAGE" ] || { echo "[smoke] 未找到 $STAGE，先跑 package_linux.sh"; exit 1; }
T=/tmp/zhiying_smoke; rm -rf "$T"; mkdir -p "$T"

echo "[smoke] 1/4 生成 10s HEVC 测试视频（testsrc2+正弦音，包内 ffmpeg）..."
"$STAGE/tools/ffmpeg/bin/ffmpeg" -hide_banner -loglevel error \
  -f lavfi -i testsrc2=size=640x360:rate=25:duration=10 \
  -f lavfi -i sine=frequency=440:duration=10 \
  -c:v libx265 -pix_fmt yuv420p -c:a aac -y "$T/hevc_test.mp4"
ls -lh "$T/hevc_test.mp4"

echo "[smoke] 2/4 Qt ffmpeg 后端解码探针（包内 lib 环境）..."
g++ -O1 -fPIC "$REPO/tools/tests/lin_hevc_probe.cpp" -o "$T/probe" \
  $(pkg-config --cflags --libs Qt6Multimedia Qt6Core) 2>&1 | tail -3
env LD_LIBRARY_PATH="$STAGE/lib" QT_PLUGIN_PATH="$STAGE/plugins" QT_MEDIA_BACKEND=ffmpeg \
  QT_QPA_PLATFORM=offscreen "$T/probe" "$T/hevc_test.mp4"
echo "[smoke] 探针退出码 $?（0=解码成功）"

echo "[smoke] 3/4 sherpa-onnx 引擎链路（模型加载+推理，静音 wav 应空转不崩）..."
"$STAGE/tools/ffmpeg/bin/ffmpeg" -hide_banner -loglevel error \
  -f lavfi -i "sine=frequency=300:duration=2" -ar 16000 -ac 1 -y "$T/t.wav"
# 参数与 sensevoiceengine.cpp 实际调用一致（--sense-voice-model 带连字符）
"$STAGE/tools/sherpa/bin/sherpa-onnx-offline" \
  --sense-voice-model="$STAGE/tools/sherpa/model.int8.onnx" \
  --tokens="$STAGE/tools/sherpa/tokens.txt" \
  --sense-voice-language=zh \
  --num-threads=2 "$T/t.wav" > "$T/sherpa.log" 2>&1
RC=$?
tail -5 "$T/sherpa.log"
echo "[smoke] sherpa 退出码 $RC（0=引擎加载并推理成功）"

echo "[smoke] 4/4 run.sh 真窗口启动（WSLg，10 秒后收尾）..."
export DISPLAY="${DISPLAY:-:0}"
"$STAGE/run.sh" > "$T/gui.log" 2>&1 &
PID=$!
sleep 10
if kill -0 "$PID" 2>/dev/null; then
  echo "[smoke] 主窗口进程存活（PID $PID）✓"
  grep -E "QSQLITE|llama-cli|程序已启动" "$T/gui.log" || true
  kill "$PID" 2>/dev/null || true
else
  echo "[smoke][FAIL] 进程已退出，日志如下："
  tail -20 "$T/gui.log"
  exit 1
fi
echo "[smoke] ALL DONE"
