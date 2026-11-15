cmake_minimum_required(VERSION 3.16)

project(ZhiYing VERSION 0.1 LANGUAGES CXX)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 本项目为 Qt6 专用（Qt Multimedia 的 video 管线 + Concurrent/Sql/Network），
# 原 Qt5 兼容分支缺 Concurrent 等组件从未可链接，已删除。
find_package(Qt6 REQUIRED COMPONENTS Widgets Multimedia MultimediaWidgets OpenGLWidgets Concurrent Sql Network)

set(PROJECT_SOURCES
        src/app/main.cpp
        src/app/logger.cpp
        src/app/logger.h
        src/app/mediautils.cpp
        src/app/mediautils.h
        src/app/theme.h
        src/app/uihelpers.h
        src/app/mainwindow.cpp
        src/app/mainwindow.h
        src/app/processregistry.cpp
        src/app/processregistry.h
        src/app/protocollink.cpp
        src/app/protocollink.h
        src/app/historystore.cpp
        src/app/historystore.h
        src/app/subtitlecoordinator.cpp
        src/app/subtitlecoordinator.h
        src/app/settingsdialog.cpp
        src/app/settingsdialog.h
        src/app/helpdialog.cpp
        src/app/helpdialog.h
        src/player/videoPlayerWidget.cpp
        src/player/videoPlayerWidget.h
        src/player/videoframeview.cpp
        src/player/videoframeview.h
        src/llm/llmutils.cpp
        src/llm/llmutils.h
        src/llm/generationguard.h
        src/llm/keyframepicker.cpp
        src/llm/keyframepicker.h
        src/agent/knowledgeagent.cpp
        src/agent/knowledgeagent.h
        src/agent/assistantdialog.cpp
        src/agent/assistantdialog.h
        src/agent/deepreadcore.h
        src/agent/plotrunner.cpp
        src/agent/plotrunner.h
        src/pdf/bibexporter.cpp
        src/pdf/bibexporter.h
        src/llm/clipfinder.cpp
        src/llm/clipfinder.h
        src/llm/summarygenerator.cpp
        src/llm/summarygenerator.h
        src/llm/knowledgeextractor.cpp
        src/llm/knowledgeextractor.h
        src/llm/cardgenerator.cpp
        src/llm/cardgenerator.h
        src/llm/frameocr.cpp
        src/llm/frameocr.h
        src/llm/qaagent.cpp
        src/llm/qaagent.h
        src/kb/knowledgestore.cpp
        src/kb/knowledgestore.h
        src/kb/knowledgemapwidget.cpp
        src/kb/knowledgemapwidget.h
        src/kb/mindmap.cpp
        src/kb/mindmap.h
        src/kb/mindmapstore.cpp
        src/kb/mindmapstore.h
        src/kb/mindmapview.cpp
        src/kb/mindmapview.h
        src/llm/mindmapgenerator.cpp
        src/llm/quizgenerator.cpp
        src/llm/quizgenerator.h
        src/llm/mindmapgenerator.h
        src/kb/cardstore.cpp
        src/kb/cardstore.h
        src/kb/segmenter.cpp
        src/kb/segmenter.h
        src/kb/framegrabber.cpp
        src/kb/framegrabber.h
        src/kb/documentstore.cpp
        src/kb/documentstore.h
        src/kb/knowledgelibrarywidget.cpp
        src/kb/knowledgelibrarywidget.h
        src/kb/obsidianexporter.cpp
        src/kb/obsidianexporter.h
        src/kb/docexporter.cpp
        src/kb/docexporter.h
        src/kb/docassetstore.cpp
        src/kb/docassetstore.h
        src/kb/docassettypes.h
        src/kb/mdrender.cpp
        src/kb/mdrender.h
        src/course/courselistview.cpp
        src/course/courselistview.h
        src/llm/pdfocr.cpp
        src/llm/pdfocr.h
        src/llm/literaturefinder.cpp
        src/llm/literaturefinder.h
        src/pdf/pdfdocstore.cpp
        src/pdf/pdfdocstore.h
        src/pdf/pdfparser.cpp
        src/pdf/pdfparser.h
        src/pdf/pagelinegroup.h
        src/pdf/pdfaligner.cpp
        src/pdf/pdfaligner.h
        src/pdf/pdfviewerwindow.cpp
        src/pdf/pdfviewerwindow.h
        src/pdf/paperlibrarywidget.cpp
        src/pdf/paperlibrarywidget.h
        src/subtitle/asrhelpers.cpp
        src/subtitle/asrhelpers.h
        src/subtitle/livesubtitlecontroller.cpp
        src/subtitle/livesubtitlecontroller.h
        src/subtitle/sensevoiceengine.cpp
        src/subtitle/sensevoiceengine.h
        src/subtitle/textpolisher.cpp
        src/subtitle/textpolisher.h
        src/subtitle/subtitletranslator.cpp
        src/subtitle/subtitletranslator.h
        src/subtitle/asrengine.cpp
        src/subtitle/asrengine.h
        src/subtitle/subtitlestore.cpp
        src/subtitle/subtitlestore.h
        src/subtitle/subtitlecache.cpp
        src/subtitle/subtitlecache.h
        src/subtitle/subtitleeditorwidget.cpp
        src/subtitle/subtitleeditorwidget.h
        src/subtitle/subtitletypes.h
        src/clip/clipstore.cpp
        src/clip/clipstore.h
        src/clip/clipdetector.cpp
        src/clip/clipdetector.h
        src/clip/clipwidgets.cpp
        src/clip/clipwidgets.h
        src/app/fontlibrary.cpp
        src/app/fontlibrary.h
        src/app/devroot.h
        src/fx/denoisepreset.cpp
        src/fx/denoisepreset.h
        src/fx/frameanalyzer.cpp
        src/fx/frameanalyzer.h
        src/fx/enhanceagent.cpp
        src/fx/enhanceagent.h
        src/fx/videoenhancer.cpp
        src/fx/videoenhancer.h
        src/fx/remaster.cpp
        src/fx/remaster.h
        src/fx/videofxworker.cpp
        src/fx/videofxworker.h
        src/task/taskmanager.cpp
        src/task/taskmanager.h
        src/task/taskpanels.cpp
        src/task/taskpanels.h
        src/task/tasktypes.h
        src/export/exportdialog.cpp
        src/export/exportdialog.h
)

qt_add_executable(ZhiYing
    MANUAL_FINALIZATION
    ${PROJECT_SOURCES}
)

# 各功能模块目录加入头文件搜索路径，源码内仍以文件名直接 include
foreach(module_dir app player course subtitle clip fx task export llm summary kb agent pdf)
    target_include_directories(ZhiYing PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/${module_dir})
endforeach()

# 开发期源码根注入（见 src/app/devroot.h）：exe 无论落在哪个构建目录（含 Qt Creator
# 误配到旧路径的情况）都能回源码树找到 tools/ 模型；发布机上该路径不存在，候选自动失效。
target_compile_definitions(ZhiYing PRIVATE ZHIYING_DEV_ROOT=${CMAKE_SOURCE_DIR})

target_link_libraries(ZhiYing PRIVATE
    Qt6::Widgets
    Qt6::Multimedia
    Qt6::MultimediaWidgets
    Qt6::OpenGLWidgets
    Qt6::Concurrent
    Qt6::Sql
    Qt6::Network
)

# ---- OpenCV（实时画质增强：双边降噪/CLAHE/Gamma/锐化）----
# Windows：产物由 tools/build_opencv.sh 编出，装在 tools/opencv/（不入 git，脚本可重建）。
# 只编 core+imgproc 两个模块（world 方案在 OpenCV 4.10 有 CMake 硬依赖问题，已弃）。
# Linux：直接用发行版包（Ubuntu: sudo apt install libopencv-dev，需 core+imgproc）。
if(WIN32)
    find_package(OpenCV QUIET PATHS "${CMAKE_SOURCE_DIR}/tools/opencv" NO_DEFAULT_PATH)
else()
    find_package(OpenCV QUIET COMPONENTS core imgproc)
endif()
if(OpenCV_FOUND)
    target_compile_definitions(ZhiYing PRIVATE HAVE_OPENCV)
    target_include_directories(ZhiYing PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(ZhiYing PRIVATE ${OpenCV_LIBS})
    message(STATUS "OpenCV: ${OpenCV_VERSION} @ ${OpenCV_DIR}")
else()
    message(FATAL_ERROR "未找到 OpenCV（实时画质增强依赖它）。请先运行: bash tools/build_opencv.sh")
endif()

# ---- Qt PDF（讲义/论文解析与查看器，可选组件）----
# 未装时 find_package 静默跳过：HAVE_QTPDF 不定义，PDF 功能自动降级（解析任务与
# 查看器给出可行动提示），编译照常通过——与 OpenCV 的硬依赖不同，这里刻意降级。
# 装法：Qt MaintenanceTool → Qt 6.8.3 → MinGW 64-bit → Additional Libraries → Qt PDF
find_package(Qt6 COMPONENTS Pdf PdfWidgets QUIET)
if(TARGET Qt6::Pdf AND TARGET Qt6::PdfWidgets)
    target_compile_definitions(ZhiYing PRIVATE HAVE_QTPDF)
    target_link_libraries(ZhiYing PRIVATE Qt6::Pdf Qt6::PdfWidgets)
    message(STATUS "Qt PDF: 已接入（讲义/论文解析可用）")
else()
    message(STATUS "Qt PDF: 未安装（PDF 功能降级；在 MaintenanceTool 勾选 Qt PDF 后重新配置即启用）")
endif()

# 构建/运行后就位：opencv DLL 拷到 exe 旁（运行时加载；Windows 布局专用，
# Linux 打包时由 tools/package_linux.sh 统一收集 .so）
if(WIN32 AND OpenCV_FOUND)
    file(GLOB OPENCV_DLLS
         "${CMAKE_SOURCE_DIR}/tools/opencv/x64/mingw/bin/*.dll")
    foreach(dll ${OPENCV_DLLS})
        add_custom_command(TARGET ZhiYing POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}" "$<TARGET_FILE_DIR:ZhiYing>")
    endforeach()
endif()

# 本项目仅面向 Qt6（≥6.1 自动设定 MACOSX_BUNDLE_GUI_IDENTIFIER，无需再处理）。
set_target_properties(ZhiYing PROPERTIES
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME "知映"
)

# 逐像素图像处理(增强/降噪)对 CPU 效率敏感：非 Debug 构建统一 -O2 提速；
# Debug 构建不加优化，保持断点/单步调试的可调试性
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ZhiYing PRIVATE $<$<NOT:$<CONFIG:Debug>>:-O2>)
endif()

include(GNUInstallDirs)
install(TARGETS ZhiYing
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(QT_VERSION_MAJOR EQUAL 6)
    qt_finalize_executable(ZhiYing)
endif()

# ---- 子项目「知映字幕」（拖入视频 → 抓音频 → 识别 → AI 优化 → 同名 .srt）----
# 与主构建共享 Qt 查找结果；产物落同一构建目录（tools/ 相对定位与主程序一致）
add_subdirectory(subprojects/subtitletool)
