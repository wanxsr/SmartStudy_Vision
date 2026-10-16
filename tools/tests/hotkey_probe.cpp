// 播放快捷键路由探针（非产品代码）：
// 验证 播放快捷键（空格/B/←→↑↓）不依赖播放器持有焦点——2026-10-16 快捷键失效修复
// （←→↑↓ 原挂在 keyPressEvent 上，焦点一离开播放器即失效；空格/B 为菜单 QAction，
// 会被聚焦控件吞掉）。用 QKeyEvent 直接投递到各焦点控件，断言行为走信号。
// 用法: hotkey_probe.exe <test.mp4>
#include "videoframeview.h"
#include "videoPlayerWidget.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <cstdio>

static int g_seeks = 0;   // statusMessage 含「快进/快退」（seekByStep 专属文案）
static int g_markers = 0; // addMarkerRequested
static int g_toggles = 0; // playbackStateChanged
static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, name)                                                    \
    do {                                                                     \
        if (cond) {                                                          \
            std::printf("PASS  %s\n", name);                                 \
            ++g_pass;                                                        \
        } else {                                                             \
            std::printf("FAIL  %s\n", name);                                 \
            ++g_fail;                                                        \
        }                                                                    \
    } while (0)

static void sendKey(QWidget *target, int key,
                    Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    QKeyEvent press(QEvent::KeyPress, key, mods);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, key, mods);
    QApplication::sendEvent(target, &release);
    QApplication::processEvents();
}

static QSlider *findVolumeSlider(VideoPlayerWidget &p)
{
    if (auto *s = p.findChild<QSlider *>(QStringLiteral("volumeSlider")))
        return s;
    const auto all = p.findChildren<QSlider *>(); // 兜底：创建序=进度条,音量
    return all.size() >= 2 ? all.at(1) : nullptr;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (argc < 2) {
        std::printf("HOTKEY_FAIL: need video arg\n");
        return 2;
    }
    const QString video = QString::fromLocal8Bit(argv[1]);

    VideoPlayerWidget player;
    QObject::connect(&player, &VideoPlayerWidget::statusMessage,
                     [](const QString &m) {
                         if (m.contains(QStringLiteral("快进"))
                             || m.contains(QStringLiteral("快退")))
                             ++g_seeks;
                     });
    QObject::connect(&player, &VideoPlayerWidget::addMarkerRequested,
                     []() { ++g_markers; });
    QObject::connect(&player, &VideoPlayerWidget::playbackStateChanged,
                     [](bool) { ++g_toggles; });

    player.resize(800, 500);
    player.setSeekStepSeconds(10);
    if (!player.openMedia(video)) {
        std::printf("HOTKEY_FAIL: openMedia\n");
        return 1;
    }
    // 等时长就绪（不主动播放，避免占音频设备）
    QElapsedTimer wait;
    wait.start();
    while (player.durationMs() <= 0 && wait.elapsed() < 15000) {
        QEventLoop loop;
        QTimer::singleShot(50, &loop, &QEventLoop::quit);
        loop.exec();
    }
    if (player.durationMs() <= 0) {
        std::printf("HOTKEY_FAIL: duration not ready\n");
        return 1;
    }
    player.setVolume(0); // 空格用例会触达 play()，静音防扰民

    QWidget *view = player.findChild<VideoFrameView *>();
    QSlider *vol = findVolumeSlider(player);
    if (!view || !vol) {
        std::printf("HOTKEY_FAIL: child widgets not found\n");
        return 1;
    }

    // 1) 焦点在画面视图：B = 加标签（修复前普通窗口 B 只在菜单 QAction，
    //    直投按键到视图无任何反应）
    view->setFocus();
    g_markers = 0;
    sendKey(view, Qt::Key_B);
    CHECK(g_markers == 1, "view_focus_B_adds_marker");

    // 2) 焦点在音量滑条：← 应快退（修复前滑条把 ← 吃成调音量）
    vol->setFocus();
    g_seeks = 0;
    sendKey(vol, Qt::Key_Left);
    CHECK(g_seeks == 1, "slider_focus_left_seeks");

    // 3) 焦点在普通按钮：空格 = 播放/暂停（修复前按钮吞空格做按钮激活）
    {
        QPushButton btn(QStringLiteral("x"), &player);
        btn.setFocus();
        g_toggles = 0;
        sendKey(&btn, Qt::Key_Space);
        QApplication::processEvents();
        CHECK(g_toggles >= 1, "button_focus_space_toggles");
        if (player.isPlaying())
            player.togglePlayPause(); // 复位暂停态
    }

    // 4) 焦点在列表：↑ 归列表移动选中行（不抢、不调音量、不 seek）
    {
        QListWidget list(&player);
        for (int i = 0; i < 3; ++i)
            list.addItem(QStringLiteral("item%1").arg(i));
        list.setCurrentRow(1);
        list.setFocus();
        const int volBefore = vol->value();
        g_seeks = 0;
        sendKey(&list, Qt::Key_Up);
        CHECK(list.currentRow() == 0 && vol->value() == volBefore && g_seeks == 0,
              "list_focus_up_stays_in_list");
    }

    // 5) 焦点在输入框：B 不被抢（文本输入不受影响）
    {
        QLineEdit edit(&player);
        edit.setFocus();
        g_markers = 0;
        sendKey(&edit, Qt::Key_B);
        CHECK(g_markers == 0, "edit_focus_B_not_stolen");
    }

    // 6) 焦点在画面视图：← 快退（回归保护：原可用路径不得坏）
    view->setFocus();
    g_seeks = 0;
    sendKey(view, Qt::Key_Left);
    CHECK(g_seeks == 1, "view_focus_left_seeks");

    player.shutdownPlayback();
    std::printf("SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
