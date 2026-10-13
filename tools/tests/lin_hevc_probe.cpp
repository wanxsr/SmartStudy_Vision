// Linux HEVC 解码探针：验证 Qt Multimedia 的 ffmpeg 后端能解码 HEVC(H.265) 视频。
// 与知映同用的 Qt6Multimedia；打包环境用包内 lib 运行，开发机用系统库。
// 用法: lin_hevc_probe <video>  → 打印时长与解码状态，退出码 0=成功
#include <QCoreApplication>
#include <QMediaPlayer>
#include <QTimer>
#include <cstdio>

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    if (argc < 2)
        return 2;

    QMediaPlayer player;
    bool done = false;
    QObject::connect(&player, &QMediaPlayer::mediaStatusChanged,
                     [&](QMediaPlayer::MediaStatus st) {
        std::printf("status=%d\n", static_cast<int>(st));
        if (st == QMediaPlayer::LoadedMedia || st == QMediaPlayer::EndOfMedia) {
            std::printf("duration_ms=%lld hasVideo=%d hasAudio=%d\n",
                        static_cast<long long>(player.duration()),
                        player.hasVideo() ? 1 : 0, player.hasAudio() ? 1 : 0);
            done = true;
            QCoreApplication::exit(player.duration() > 0 ? 0 : 3);
        } else if (st == QMediaPlayer::InvalidMedia) {
            done = true;
            QCoreApplication::exit(4); // 解码失败
        }
    });
    QObject::connect(&player, &QMediaPlayer::errorOccurred,
                     [&](QMediaPlayer::Error, const QString &msg) {
        std::printf("error=%s\n", msg.toUtf8().constData());
        done = true;
        QCoreApplication::exit(4);
    });

    player.setSource(QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1])));
    player.play();
    // 15 秒兜底超时
    QTimer::singleShot(15000, [&]() {
        if (!done) {
            std::printf("timeout: no media status\n");
            QCoreApplication::exit(5);
        }
    });
    return app.exec();
}
