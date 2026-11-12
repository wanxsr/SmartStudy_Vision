# ===== 子项目「知映字幕」SubtitleTool =====
# 拖入视频 → 抓音频 → SenseVoice 识别 → AI 校对 → 烧录字幕视频（默认）/ 同名 .srt。
# 复用主源码树的字幕管线（SHARED_SOURCES 直接编译 ${REPO_ROOT}/src 下文件，不复制代码、
# 与主程序同源同行为）；AppSettings 由 appsettings_compat.cpp 提供（同键名读写，配置互通）。
# 既被根 CMakeLists add_subdirectory 进主构建，也可独立 configure：
#   cmake -S <repo>/subprojects/subtitletool -B <build>   （Qt6 需在 CMAKE_PREFIX_PATH）

# 独立构建时补齐工程头（根构建下这些已由根 CMakeLists 全局设定，此处幂等）
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_LIST_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(SubtitleTool VERSION 0.1 LANGUAGES CXX)
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

set(REPO_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Concurrent Sql)
# 【刻意不引入 Qt6::Multimedia】2026-11-12 实测：进程加载 Multimedia 内置的 FFmpeg
# 库后，会被 Windows 安全机制按"未签名程序内嵌 FFmpeg"行为特征动态拦截其进程树的
# 全部文件写入（音频抽取/烧录/日志全灭）。预览因此改为 ffmpeg 抽帧 + QTimer 轮播
#（见 previewpanel），进程内不再出现任何 FFmpeg 库。

# 子项目自有源码：管线编排 + 云端翻译器 + 拖拽窗口 + 烧录工具/预览面板 + API 设置对话框/配置库 + 入口 + AppSettings 兼容层
set(SUBTOOL_SOURCES
    subtitlepipeline.cpp
    subtitlepipeline.h
    subtitletranslator.cpp
    subtitletranslator.h
    videoburner.cpp
    videoburner.h
    previewpanel.cpp
    previewpanel.h
    dropwindow.cpp
    dropwindow.h
    apidialog.cpp
    apidialog.h
    apiconfigstore.cpp
    apiconfigstore.h
    main.cpp
    appsettings_compat.cpp
)

# 与主程序共享的管线源码（音视频定位/识别/校对/存储/日志/子进程注册/字体库）
set(SHARED_SOURCES
    ${REPO_ROOT}/src/subtitle/asrengine.cpp        ${REPO_ROOT}/src/subtitle/asrengine.h
    ${REPO_ROOT}/src/subtitle/sensevoiceengine.cpp ${REPO_ROOT}/src/subtitle/sensevoiceengine.h
    ${REPO_ROOT}/src/subtitle/asrhelpers.cpp       ${REPO_ROOT}/src/subtitle/asrhelpers.h
    ${REPO_ROOT}/src/subtitle/subtitlestore.cpp    ${REPO_ROOT}/src/subtitle/subtitlestore.h
    ${REPO_ROOT}/src/subtitle/subtitletypes.h
    ${REPO_ROOT}/src/subtitle/textpolisher.cpp     ${REPO_ROOT}/src/subtitle/textpolisher.h
    ${REPO_ROOT}/src/llm/llmutils.cpp              ${REPO_ROOT}/src/llm/llmutils.h
    ${REPO_ROOT}/src/llm/generationguard.h
    ${REPO_ROOT}/src/app/logger.cpp                ${REPO_ROOT}/src/app/logger.h
    ${REPO_ROOT}/src/app/processregistry.cpp       ${REPO_ROOT}/src/app/processregistry.h
    ${REPO_ROOT}/src/app/mediautils.cpp            ${REPO_ROOT}/src/app/mediautils.h
    ${REPO_ROOT}/src/app/fontlibrary.cpp           ${REPO_ROOT}/src/app/fontlibrary.h
    ${REPO_ROOT}/src/app/devroot.h
)

qt_add_executable(SubtitleTool
    ${SUBTOOL_SOURCES}
    ${SHARED_SOURCES}
)

# 头文件搜索路径：管线源码 #include "文件名" 直解析。
# src/silence 仅被 asrhelpers.h/sensevoiceengine.cpp 的头链包含（silencestore.h）；
# src/fx 仅为 settingsdialog.h 的 include 链（videoenhancer.h，Qt 头文件、无 OpenCV）——
# 两个目录都不编译任何源码。
target_include_directories(SubtitleTool PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${REPO_ROOT}/src/app
    ${REPO_ROOT}/src/subtitle
    ${REPO_ROOT}/src/llm
    ${REPO_ROOT}/src/silence
    ${REPO_ROOT}/src/fx
)

# 开发期源码根注入（与主程序同款，见 src/app/devroot.h）：exe 落在任何构建目录都能
# 回源码树找 tools/sherpa、tools/llama 模型；发布机上该路径不存在，候选自动失效
target_compile_definitions(SubtitleTool PRIVATE ZHIYING_DEV_ROOT=${REPO_ROOT})

target_link_libraries(SubtitleTool PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Concurrent
    Qt6::Network
    Qt6::Sql
)

set_target_properties(SubtitleTool PROPERTIES
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME "知映字幕"
    # 与知映.exe 同落构建目录根：exe 相对定位（../../tools/sherpa 等）与主程序布局一致。
    # 【2026-11-12 关键】统一强制输出到**根构建目录**（而非子项目自身构建目录）：
    # 本机安全机制对"从 subprojects/subtitletool/build 下启动的进程"拦截其全部文件
    # 写入（同 exe 放根构建目录即放行，同刻对照实测），根目录 = 久经验证的放行路径。
    # 根项目会话构建时 CMAKE_BINARY_DIR 本就是根目录，此设置对两种会话等价。
    RUNTIME_OUTPUT_DIRECTORY ${REPO_ROOT}/build/Desktop_Qt_6_8_3_MinGW_64_bit-Debug
)

# 与主程序一致：逐帧/逐窗处理对 CPU 效率敏感，非 Debug 统一 -O2；Debug 保持可调试
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(SubtitleTool PRIVATE $<$<NOT:$<CONFIG:Debug>>:-O2>)
endif()
