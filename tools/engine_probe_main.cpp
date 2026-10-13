// 临时诊断工具：直接调用应用内的 SenseVoiceEngine::runRange，复现完整引擎路径
// 编译（链接 Debug 构建目录 obj，见 AGENTS 2026-10-11 探针条目）；运行须把
// tools/sherpa/*/bin 放进 PATH（sherpa-onnx-offline.exe 及其 DLL）。
#include "sensevoiceengine.h"
#include "subtitletypes.h"
#include "logger.h"

#include <QCoreApplication>
#include <QDebug>
#include <QTimer>
#include <cstdio>
#include <memory>

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));

    // 中文路径经控制台 argv 会 GBK mojibake（AGENTS 9-06 已记）——不带参数时用
    // 源码内置路径（UTF-8 字面量 + -fexec-charset=UTF-8 编码正确）
    const QString video = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                   : QStringLiteral("D:/MP4/猴博士.mp4");
    const qint64 start = argc > 2 ? QString::fromLocal8Bit(argv[2]).toLongLong() : 60000;

    fprintf(stderr, "probe-start\n");
    fflush(stderr);
    QTimer::singleShot(0, &a, [&a, video, start]() {
        std::unique_ptr<SenseVoiceEngine> engine(new SenseVoiceEngine);
        const QVector<Subtitle::Cue> cues = engine->runRange(
            video, start, 45000,
            [](int pct, const QString &step) { qDebug() << "progress" << pct << step; },
            {});
        // 引擎内部日志已由 Logger 落 err.log（不再有内存 buffer 接口）
        fprintf(stderr, "==== cues: %d\n", int(cues.size()));
        for (const Subtitle::Cue &c : cues)
            fprintf(stderr, "%.2f-%.2f  %s\n", c.start / 1000.0, c.end / 1000.0,
                    c.text.toUtf8().constData());
        fflush(stderr);
        a.quit();
    });
    return a.exec();
}
