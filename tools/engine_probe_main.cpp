// 临时诊断工具：直接调用应用内的 SenseVoiceEngine::runRange，复现完整引擎路径
#include "sensevoiceengine.h"
#include "subtitletypes.h"
#include "logger.h"

#include <QCoreApplication>
#include <QDebug>
#include <QTimer>
#include <cstdio>
#include <memory>

static void dumpLogs(const char *tag)
{
    const QStringList lines = Logger::instance().buffer().split(QLatin1Char('\n'));
    for (const QString &l : lines)
        fprintf(stderr, "[%s] %s\n", tag, l.toUtf8().constData());
    fflush(stderr);
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("SmartStudyVision"));
    QCoreApplication::setApplicationName(QStringLiteral("SmartStudy_Vision"));

    const QString video = argv[1];
    const qint64 start = QString::fromLocal8Bit(argv[2]).toLongLong();

    fprintf(stderr, "probe-start\n");
    fflush(stderr);
    QTimer::singleShot(0, &a, [&a, video, start]() {
        std::unique_ptr<SenseVoiceEngine> engine(new SenseVoiceEngine);
        const QVector<Subtitle::Cue> cues = engine->runRange(
            video, start, 45000,
            [](int pct, const QString &step) { qDebug() << "progress" << pct << step; },
            {});
        dumpLogs("log");
        fprintf(stderr, "==== cues: %d\n", int(cues.size()));
        for (const Subtitle::Cue &c : cues)
            fprintf(stderr, "%.2f-%.2f  %s\n", c.start / 1000.0, c.end / 1000.0,
                    c.text.toUtf8().constData());
        fflush(stderr);
        a.quit();
    });
    return a.exec();
}
