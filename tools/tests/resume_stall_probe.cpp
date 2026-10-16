// 续接停滞复现探针：种子部分进度（60s~4min）→ LiveSubtitleController::startFor
// → 模拟播放头线性推进 → 观察 stateChanged 窗口推进是否停滞
#include "livesubtitlecontroller.h"
#include "subtitlestore.h"
#include "subtitletypes.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTimer>
#include <cstdio>

static QElapsedTimer g_wall;
static QString g_lastState;
static QElapsedTimer g_lastActivity;
static int g_cues = 0;

static void note(const QString &s)
{
    std::printf("[%6.1fs] %s\n", g_wall.elapsed() / 1000.0, s.toUtf8().constData());
    fflush(stdout);
    g_lastState = s;
    g_lastActivity.start();
}

int main(int argc, char **argv)
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    g_wall.start();
    g_lastActivity.start();

    const QString video = QStringLiteral("C:/Users/28605/AppData/Local/Temp/asrtest/resume_video.mp4");
    const qint64 kDuration = 946000;

    // 1) 种子部分进度：67 条覆盖 60s~4min（模拟上次识别到一半）
    QVector<Subtitle::Cue> seed;
    for (int i = 0; i < 67; ++i) {
        Subtitle::Cue c;
        c.start = 60000 + i * 3000;
        c.end = c.start + 2500;
        c.text = QStringLiteral("种子字幕第%1句，覆盖已识别区间的模拟内容").arg(i);
        seed << c;
    }
    SubtitleStore::instance().setCues(video, seed);
    note(QStringLiteral("种子 %1 条（覆盖 60s~%2s）").arg(67).arg((60000 + 66 * 3000 + 2500) / 1000));

    // 2) 控制器 + 模拟播放头（从 60s 线性推进，1x 速度）
    LiveSubtitleController ctrl;
    QObject::connect(&ctrl, &LiveSubtitleController::stateChanged, [](const QString &s) {
        if (!s.isEmpty())
            note(QStringLiteral("state: %1").arg(s));
    });
    QObject::connect(&ctrl, &LiveSubtitleController::cuesUpdated, [&](const QString &) {
        ++g_cues;
    });
    QObject::connect(&ctrl, &LiveSubtitleController::recognitionComplete, [&](const QString &) {
        note(QStringLiteral("RECOGNITION_COMPLETE (cuesUpdated=%1 次)").arg(g_cues));
        QCoreApplication::exit(0);
    });
    QObject::connect(&ctrl, &LiveSubtitleController::recognitionFailed,
                     [&](const QString &, const QString &r) {
                         note(QStringLiteral("RECOGNITION_FAILED: %1").arg(r));
                         QCoreApplication::exit(1);
                     });
    ctrl.setPositionProvider([&]() {
        return qint64(60000 + g_wall.elapsed()); // 模拟从 60s 起 1x 播放
    });
    ctrl.startFor(video, 60000, kDuration);
    note(QStringLiteral("startFor(60s, %1s)").arg(kDuration / 1000));

    // 3) 停滞检测：45s 无任何活动 → 放弃并报告
    QTimer stallCheck;
    int quitTimer = 0;
    QObject::connect(&stallCheck, &QTimer::timeout, [&]() {
        if (g_lastActivity.elapsed() > 45000) {
            note(QStringLiteral("STALL: %1s 无活动（最后状态: %2）")
                     .arg(g_lastActivity.elapsed() / 1000)
                     .arg(g_lastState));
            QCoreApplication::exit(2);
        }
        if (++quitTimer > 60) { // 60×2s=120s 正常上限保护
            note(QStringLiteral("TIMEOUT guard"));
            QCoreApplication::exit(3);
        }
    });
    stallCheck.start(2000);
    return a.exec();
}
