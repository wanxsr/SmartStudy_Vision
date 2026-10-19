// ===== SenseVoice 批量识别分块探针：真机 sherpa 走 run() 的 180s 分块路径 =====
// 链接 Debug 构建目录全量 obj（见 tools/asr_batch_probe.sh）。按 argv[1] 分模式：
//   run    —— 对 ~200s 语音 wav 跑 SenseVoiceEngine::run：进度 20→100 单调收尾、
//             onCue 流式先于收尾进度、cue 有序有效、相邻条不再呈“边界重复碎片”
//             （mergeBoundaryCues 恒为 nullopt = 窗间去重已生效）、跨窗覆盖
//             （存在 start≥170s 的条目 = 第二窗确实跑了）；--expect-speech 时 cue 非空
//   cancel —— run 起跑后请求取消：应快速返回空表且 cancelRequested=true
// QSettings 隔离：org/app=ZhiYingAsrProbe，绝不碰用户真实配置。
#include "sensevoiceengine.h"
#include "subtitletypes.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSettings>
#include <QThread>
#include <QVector>

#include <atomic>
#include <cstdio>
#include <thread>

static int g_fail = 0;

static void check(const char *name, bool ok, const QString &detail = QString())
{
    std::printf("[%s] %s  %s\n", ok ? "PASS" : "FAIL", name, detail.toUtf8().constData());
    std::fflush(stdout);
    if (!ok)
        ++g_fail;
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYingAsrProbe"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYingAsrProbe"));
    if (argc < 3) {
        std::printf("用法: asr_batch_probe <run|cancel> <wav>\n");
        return 2;
    }
    const QString mode = QString::fromLocal8Bit(argv[1]);
    // 中文路径经 argv 会烂在 ANSI 转换里：支持环境变量传入（Qt 读 Windows 宽字符环境）
    QString wav = QString::fromLocal8Bit(argv[2]);
    if (const QString viaEnv = qEnvironmentVariable("ASR_PROBE_MEDIA"); !viaEnv.isEmpty())
        wav = viaEnv;
    // 时长可参数化（默认 200s）：用于单变量验证“sherpa 长输入崩溃”的长度阈值
    qint64 totalMs = 200000;
    for (int i = 3; i < argc; ++i) {
        const QByteArray a = argv[i];
        if (a.startsWith("--duration-ms="))
            totalMs = a.mid(qstrlen("--duration-ms=")).toLongLong();
    }

    if (mode == QStringLiteral("run")) {
        bool expectSpeech = false;
        for (int i = 3; i < argc; ++i)
            if (QByteArray(argv[i]) == "--expect-speech")
                expectSpeech = true;
        SenseVoiceEngine engine;
        QVector<Subtitle::Cue> streamed;
        // 事件序列：progress 记 (pct, elapsed)；onCue 记 (-1, elapsed)
        QVector<QPair<int, qint64>> events;
        QElapsedTimer clock;
        clock.start();
        const QVector<Subtitle::Cue> cues = engine.run(
            wav, totalMs,
            [&](int pct, const QString &step) {
                events << qMakePair(pct, clock.elapsed());
                Q_UNUSED(step);
            },
            [&](const Subtitle::Cue &c) {
                streamed << c;
                events << qMakePair(-1, clock.elapsed());
            });

        // 1) 进度单调、范围 [20,100]、收尾 100
        int lastPct = 0;
        bool monotonic = true, inRange = true, endsAt100 = false;
        for (const auto &e : events) {
            if (e.first < 0)
                continue;
            if (e.first < lastPct)
                monotonic = false;
            if (e.first < 20 || e.first > 100)
                inRange = false;
            lastPct = e.first;
        }
        for (int i = events.size() - 1; i >= 0; --i) {
            if (events.at(i).first >= 0) {
                endsAt100 = events.at(i).first == 100;
                break;
            }
        }
        check("进度单调不回退", monotonic);
        check("进度在 [20,100]", inRange);
        check("进度收尾 100", endsAt100);
        check("进度事件非空", events.size() > 0);

        // 2) onCue 流式：先于收尾进度到达、条数与返回值一致（零字幕时无从断言流式）
        qint64 lastProgressMs = -1, firstCueMs = -1;
        for (const auto &e : events) {
            if (e.first >= 0)
                lastProgressMs = e.second;
            else if (firstCueMs < 0)
                firstCueMs = e.second;
        }
        if (!cues.isEmpty()) {
            check("onCue 先于收尾进度（流式生效）",
                  firstCueMs >= 0 && firstCueMs <= lastProgressMs);
        }
        // onCue 按窗流式（窗内碎条已并），返回值再做窗间劈句去重——去重只减不增
        check("onCue 条数 ≥ 返回条数（窗间去重只减不增）",
              streamed.size() >= cues.size() && streamed.size() - cues.size() <= 4,
              QStringLiteral("流式 %1 / 返回 %2").arg(streamed.size()).arg(cues.size()));

        // 3) cue 有序、有效
        bool sortedValid = true;
        for (int i = 0; i < cues.size(); ++i) {
            if (!cues.at(i).isValid())
                sortedValid = false;
            if (i > 0 && cues.at(i).start < cues.at(i - 1).start)
                sortedValid = false;
        }
        check("cue 有效且按 start 有序", sortedValid);

        // 4) 窗间劈句去重已生效：任意相邻对都不再是“边界重复碎片”
        bool dupFree = true;
        for (int i = 1; i < cues.size(); ++i) {
            if (Subtitle::mergeBoundaryCues(cues.at(i - 1), cues.at(i)).has_value()) {
                dupFree = false;
                std::printf("       残留碎片 @%d: «%s» + «%s»\n", i,
                            cues.at(i - 1).text.toUtf8().constData(),
                            cues.at(i).text.toUtf8().constData());
            }
        }
        check("相邻条无边界重复碎片", dupFree);

        // 5) 跨窗覆盖：最后一窗（尾段前 30s 起）确实产出了字幕
        bool crossesWindow = false;
        for (const Subtitle::Cue &c : cues)
            if (c.start >= totalMs - 30000)
                crossesWindow = true;
        if (totalMs > 90000) // 不足两窗的参数化跑法不校验跨窗
            check("存在最后一窗的字幕", crossesWindow);

        if (expectSpeech) {
            check("语音素材识别出字幕（cue 非空）", !cues.isEmpty());
        } else {
            std::printf("[INFO] 素材无有效语音：仅校验分块结构，不断言 cue 非空\n");
        }
    } else if (mode == QStringLiteral("cancel")) {
        SenseVoiceEngine engine;
        std::atomic<bool> done{false};
        QVector<Subtitle::Cue> result;
        QElapsedTimer clock;
        clock.start();
        std::thread worker([&]() {
            result = engine.run(wav, totalMs, nullptr, nullptr);
            done = true;
        });
        while (!done && clock.elapsed() < 5000)
            QThread::msleep(50);
        engine.requestCancel();
        worker.join();
        const qint64 total = clock.elapsed();
        check("取消前确有实际工作（≥0.5s，防上游坏了导致空过）", total >= 500,
              QStringLiteral("耗时 %1ms").arg(total));
        check("取消后返回空表", result.isEmpty());
        check("取消标志置位", engine.cancelRequested());
        check("取消及时（<60s）", total < 60000,
              QStringLiteral("耗时 %1s").arg(total / 1000));
    } else {
        std::printf("未知模式: %s\n", qPrintable(mode));
        return 2;
    }

    std::printf("\n%s（%d 项失败）\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
