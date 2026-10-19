#!/usr/bin/env bash
# ===== 循环修复五项插桩自测：全量 obj 链接（自动跟进当日全部代码）=====
# 用法: bash tools/fixes_probe.sh <timeout|seed|polish|export|settings|qsel|all>
# 依赖: build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug（Debug 构建产物）、tools/opencv、ffmpeg
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug"
QT=/c/Qt/6.8.3/mingw_64
MINGW=/c/Qt/Tools/mingw1310_64
OPENCV="$ROOT/tools/opencv/x64/mingw"
FFBIN=/d/Tools/ffmpeg/ffmpeg-8.1.2-full_build-shared/bin
WORK="$ROOT/build/fixprobe_work"
EXE="$BUILD/fixes_probe.exe"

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
    $INC $QINC "$ROOT/tools/tests/fixes_probe.cpp" $OBJS "$MOCOBJ" -o "$EXE" \
    -L"$QT/lib" -L"$OPENCV/lib" \
    -lQt6Widgets -lQt6Gui -lQt6Network -lQt6Multimedia -lQt6MultimediaWidgets \
    -lQt6OpenGLWidgets -lQt6OpenGL -lQt6Concurrent -lQt6Sql -lQt6Core -lQt6EntryPoint \
    -lopencv_imgproc4100 -lopencv_core4100 2> "$WORK/link.log"; then
    echo "[FATAL] 链接失败:"; grep -E "undefined|error" "$WORK/link.log" | head -40; exit 1
fi

prepare_fixtures() {
    echo "==> 准备测试素材 ..."
    "$FFBIN/ffmpeg.exe" -y -hide_banner -loglevel error \
        -f lavfi -i testsrc2=size=320x240:rate=15:duration=90 \
        -f lavfi -i sine=frequency=440:duration=90 \
        -c:v libx264 -preset ultrafast -pix_fmt yuv420p -c:a aac -shortest \
        "$WORK/src_good.mp4"
    cp -f "$WORK/src_good.mp4" "$WORK/seed_video.mp4"
    printf "this is not a video" > "$WORK/src_corrupt.mp4"
    "$FFBIN/ffmpeg.exe" -y -hide_banner -loglevel error -f lavfi -i anullsrc=r=16000:cl=mono -t 30 -c:a aac "$WORK/silent.mp4"
    printf 'OLD-MASTERPIECE' > "$WORK/old_output.mp4"
}

run() {
    echo "==> 运行 fixes_probe $1 ..."
    PATH="$QT/bin:$MINGW/bin:$OPENCV/bin:$FFBIN:$PATH" QT_QPA_PLATFORM=offscreen \
        FIXPROBE_WORK="$WORK" FIXPROBE_ROOT="$ROOT" "$EXE" "$1"
}

MODE="${1:-all}"
case "$MODE" in
    timeout)
        run timeout ;;
    seed|polish|export|settings|qsel|settings2|export2|qsel2|db5|fuzz6|seed6|fx9|subcancel|mockload)
        prepare_fixtures
        run "$MODE" ;;
    all)
        prepare_fixtures
        rc=0
        for m in timeout seed subcancel mockload polish export settings qsel settings2 export2 qsel2 db5 fuzz6 seed6 fx9; do
            run "$m" || rc=1
            echo
        done
        exit $rc ;;
    *)
        echo "usage: $0 <timeout|seed|polish|export|settings|qsel|settings2|export2|all>"; exit 2 ;;
esac
