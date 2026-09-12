cmake_minimum_required(VERSION 3.16)

project(SmartStudy_Vision VERSION 0.1 LANGUAGES CXX)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets)
if(QT_VERSION_MAJOR EQUAL 6)
    find_package(Qt6 REQUIRED COMPONENTS Widgets Multimedia MultimediaWidgets OpenGLWidgets Concurrent Sql Network)
else()
    find_package(Qt5 REQUIRED COMPONENTS Widgets)
endif()

set(PROJECT_SOURCES
        src/app/main.cpp
        src/app/logger.cpp
        src/app/logger.h
        src/app/theme.h
        src/app/mainwindow.cpp
        src/app/mainwindow.h
        src/app/processregistry.cpp
        src/app/processregistry.h
        src/app/historystore.cpp
        src/app/historystore.h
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
        src/llm/cliplabeler.cpp
        src/llm/cliplabeler.h
        src/llm/aiclipdetector.cpp
        src/llm/aiclipdetector.h
        src/llm/summarygenerator.cpp
        src/llm/summarygenerator.h
        src/summary/videosummarywidget.cpp
        src/summary/videosummarywidget.h
        src/course/courselistview.cpp
        src/course/courselistview.h
        src/subtitle/asrhelpers.cpp
        src/subtitle/asrhelpers.h
        src/subtitle/livesubtitlecontroller.cpp
        src/subtitle/livesubtitlecontroller.h
        src/subtitle/sensevoiceengine.cpp
        src/subtitle/sensevoiceengine.h
        src/subtitle/textpolisher.cpp
        src/subtitle/textpolisher.h
        src/subtitle/whisperengine.cpp
        src/subtitle/whisperengine.h
        src/subtitle/whispercliengine.cpp
        src/subtitle/whispercliengine.h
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
        src/silence/silencestore.cpp
        src/silence/silencestore.h
        src/silence/silencedetector.cpp
        src/silence/silencedetector.h
        src/silence/silencewidgets.cpp
        src/silence/silencewidgets.h
        src/app/fontlibrary.cpp
        src/app/fontlibrary.h
        src/fx/denoisepreset.cpp
        src/fx/denoisepreset.h
        src/fx/videoenhancer.cpp
        src/fx/videoenhancer.h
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

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    qt_add_executable(SmartStudy_Vision
        MANUAL_FINALIZATION
        ${PROJECT_SOURCES}
    )
# Define target properties for Android with Qt 6 as:
#    set_property(TARGET SmartStudy_Vision APPEND PROPERTY QT_ANDROID_PACKAGE_SOURCE_DIR
#                 ${CMAKE_CURRENT_SOURCE_DIR}/android)
# For more information, see https://doc.qt.io/qt-6/qt-add-executable.html#target-creation
else()
    if(ANDROID)
        add_library(SmartStudy_Vision SHARED
            ${PROJECT_SOURCES}
        )
# Define properties for Android with Qt 5 after find_package() calls as:
#    set(ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android")
    else()
        add_executable(SmartStudy_Vision
            ${PROJECT_SOURCES}
        )
    endif()
endif()

# 各功能模块目录加入头文件搜索路径，源码内仍以文件名直接 include
foreach(module_dir app player course subtitle clip silence fx task export llm summary)
    target_include_directories(SmartStudy_Vision PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/${module_dir})
endforeach()

if(QT_VERSION_MAJOR EQUAL 6)
    target_link_libraries(SmartStudy_Vision PRIVATE
        Qt6::Widgets
        Qt6::Multimedia
        Qt6::MultimediaWidgets
        Qt6::OpenGLWidgets
        Qt6::Concurrent
        Qt6::Sql
        Qt6::Network
    )
else()
    target_link_libraries(SmartStudy_Vision PRIVATE Qt5::Widgets)
endif()

# Qt for iOS sets MACOSX_BUNDLE_GUI_IDENTIFIER automatically since Qt 6.1.
# If you are developing for iOS or macOS you should consider setting an
# explicit, fixed bundle identifier manually though.
if(${QT_VERSION} VERSION_LESS 6.1.0)
  set(BUNDLE_ID_OPTION MACOSX_BUNDLE_GUI_IDENTIFIER com.example.SmartStudy_Vision)
endif()
set_target_properties(SmartStudy_Vision PROPERTIES
    ${BUNDLE_ID_OPTION}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

# 逐像素图像处理(增强/降噪)对 CPU 敏感，统一开 -O2 提速，避免掉帧/卡顿
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(SmartStudy_Vision PRIVATE -O2)
endif()

include(GNUInstallDirs)
install(TARGETS SmartStudy_Vision
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(QT_VERSION_MAJOR EQUAL 6)
    qt_finalize_executable(SmartStudy_Vision)
endif()
