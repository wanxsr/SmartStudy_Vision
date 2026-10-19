#!/usr/bin/env bash
# ===== SenseVoice 批量识别分块真机探针：全量 obj 链接（自动跟进当日全部代码）=====
# 素材：PowerShell SAPI 合成中文语音 → ffmpeg 归一成 200s/16k 单声道 wav
#（>180s 才会触发第二窗）。SAPI 不可用/合成出来是静音时自动降级为纯结构校验。
# 用法: bash tools/asr_batch_probe.sh
# 依赖: build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug（Debug 构建产物）、tools/sherpa、ffmpeg
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug"
QT=/c/Qt/6.8.3/mingw_64
MINGW=/c/Qt/Tools/mingw1310_64
FFBIN=/d/Tools/ffmpeg/ffmpeg-8.1.2-full_build-shared/bin
FFEXE='D:/Tools/ffmpeg/ffmpeg-8.1.2-full_build-shared/bin/ffmpeg.exe'
WORK="$ROOT/build/asrprobe_work"
EXE="$BUILD/asr_batch_probe.exe"
mkdir -p "$WORK"

if [ ! -d "$BUILD/CMakeFiles/ZhiYing.dir/src" ]; then
    echo "[FATAL] 未找到 Debug 构建目录: $BUILD"; exit 1
fi

echo "==> 收集全量 obj ..."
OBJS=$(find "$BUILD/CMakeFiles/ZhiYing.dir/src" -name '*.cpp.obj' ! -name 'main.cpp.obj')
MOCOBJ="$BUILD/CMakeFiles/ZhiYing.dir/ZhiYing_autogen/mocs_compilation.cpp.obj"
if [ ! -f "$MOCOBJ" ]; then echo "[FATAL] 缺 $MOCOBJ"; exit 1; fi

echo "==> 编译探针（全量 obj 链接）..."
INC="-I$ROOT/src -I$ROOT/src/app -I$ROOT/src/task -I$ROOT/src/export -I$ROOT/src/subtitle -I$ROOT/src/llm -I$ROOT/src/silence -I$ROOT/src/fx -I$ROOT/src/agent -I$ROOT/src/kb -I$ROOT/src/player -I$ROOT/src/clip -I$ROOT/src/course -I$ROOT/src/summary"
QINC="-I$QT/include -I$QT/include/QtCore -I$QT/include/QtGui -I$QT/include/QtWidgets -I$QT/include/QtNetwork -I$QT/include/QtMultimedia -I$QT/include/QtMultimediaWidgets -I$QT/include/QtSql -I$QT/include/QtConcurrent"
if ! PATH="$QT/bin:$MINGW/bin:$PATH" g++ -std=gnu++17 -O0 -g -fexec-charset=UTF-8 \
    $INC $QINC "$ROOT/tools/tests/asr_batch_probe.cpp" $OBJS "$MOCOBJ" -o "$EXE" \
    -L"$QT/lib" -L"$ROOT/tools/opencv/x64/mingw/lib" \
    -lQt6Widgets -lQt6Gui -lQt6Network -lQt6Multimedia -lQt6MultimediaWidgets \
    -lQt6OpenGLWidgets -lQt6OpenGL -lQt6Concurrent -lQt6Sql -lQt6Core -lQt6EntryPoint \
    -lopencv_imgproc4100 -lopencv_core4100 2> "$WORK/link.log"; then
    echo "[FATAL] 链接失败:"; grep -E "undefined|error" "$WORK/link.log" | head -40; exit 1
fi

echo "==> 合成语音素材（SAPI TTS）..."
# 注意：Windows PowerShell 5.1 把无 BOM 的 .ps1 当 ANSI 读，中文会炸串破坏语法——
# 必须写 UTF-8 BOM；语音显式选中文 Huihui（缺席时回退默认）。
{
    printf '\xef\xbb\xbf'
    cat <<'PS1'
Add-Type -AssemblyName System.Speech
$s = New-Object System.Speech.Synthesis.SpeechSynthesizer
try { $s.SelectVoice('Microsoft Huihui Desktop') } catch {}
$s.SetOutputToWaveFile('BUILD_DIR_PLACEHOLDER\build\asrprobe_work\tts_raw.wav')
1..50 | ForEach-Object {
    $s.Speak("第 $_ 段。今天我们讲解数据结构中栈和队列的基本操作，入栈和出栈都发生在栈顶。")
}
$s.Dispose()
PS1
} > "$WORK/tts_gen.ps1"
sed -i "s|BUILD_DIR_PLACEHOLDER|$(cygpath -w "$ROOT" | sed 's/\\/\\\\/g')|" "$WORK/tts_gen.ps1"
rm -f "$WORK/tts_raw.wav"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$WORK")\\tts_gen.ps1" \
    > "$WORK/tts.log" 2>&1

EXPECT_SPEECH_ARGS=""
if [ -f "$WORK/tts_raw.wav" ]; then
    MEAN=$(PATH="$FFBIN:$PATH" "$FFBIN/ffmpeg.exe" -hide_banner -i "$(cygpath -w "$WORK")\\tts_raw.wav" \
        -af volumedetect -f null - 2>&1 | grep mean_volume | grep -oE '\-?[0-9]+(\.[0-9]+)? dB')
    echo "    TTS 平均响度: ${MEAN:-未知}"
    # 只取数值部分比较（带 " dB" 后缀的字符串会被 awk 当字符串做字典序比较而出错）
    MEANVAL=$(printf '%s' "$MEAN" | grep -oE -- '-?[0-9]+(\.[0-9]+)?' | head -1)
    if [ -n "$MEANVAL" ] && awk -v v="$MEANVAL" 'BEGIN{exit !(v+0 > -55)}'; then
        EXPECT_SPEECH_ARGS="--expect-speech"
    fi
else
    echo "    [WARN] TTS 未产出 wav（SAPI 不可用？）：降级为纯结构校验"
fi

echo "==> 归一成 200s / 16k 单声道 ..."
PATH="$FFBIN:$PATH" "$FFBIN/ffmpeg.exe" -y -hide_banner -loglevel error \
    -i "$(cygpath -w "$WORK")\\tts_raw.wav" -af apad -t 200 -ar 16000 -ac 1 \
    "$(cygpath -w "$WORK")\\probe_asr.wav"
if [ ! -f "$WORK/probe_asr.wav" ]; then
    echo "[FATAL] 素材归一失败"; exit 1
fi

WAVWIN="$(cygpath -w "$WORK")\\probe_asr.wav"
export FFMPEG_BIN="$FFEXE"

echo "==> 模式 run：200s 分块识别 ..."
( cd "$BUILD" && PATH="$QT/bin:$MINGW/bin:$FFBIN:$PATH" ./asr_batch_probe.exe run "$WAVWIN" $EXPECT_SPEECH_ARGS --duration-ms=200000 )
rc_run=$?

echo "==> 模式 cancel：起跑即取消 ..."
( cd "$BUILD" && PATH="$QT/bin:$MINGW/bin:$FFBIN:$PATH" ./asr_batch_probe.exe cancel "$WAVWIN" )
rc_cancel=$?

echo
if [ $rc_run -eq 0 ] && [ $rc_cancel -eq 0 ]; then
    echo "探针全部通过"
    exit 0
fi
echo "探针失败: run=$rc_run cancel=$rc_cancel"
exit 1
