#include "asrengine.h"

#include <QSettings>
#include <QThread>
#include <QtGlobal>

#include <atomic>

#include "asrhelpers.h"
#include "logger.h"
#include "sensevoiceengine.h"

// ============================ 模拟引擎 ============================
// 说明：不真正做语音识别，仅演示“提取音频→语音识别→输出字幕”的完整进度流程，
// 并按视频时长生成可编辑的示例字幕。接入真实模型时替换本文件实现即可。
namespace {

struct MockPhrase
{
    const char *text;
};

const MockPhrase kPhrases[] = {
    {"同学们好，欢迎来到本节课程。"},
    {"上一讲我们学习了基础知识。"},
    {"今天的内容会围绕核心概念展开。"},
    {"首先看一个实际的应用场景。"},
    {"请留意这里的推导过程。"},
    {"这个公式在考试中经常出现。"},
    {"我们结合图形来理解它的含义。"},
    {"对比两种方法的优缺点。"},
    {"这里很容易出错，需要特别小心。"},
    {"动手写一遍代码，印象会更深刻。"},
    {"运行结果和我们预期的一致。"},
    {"再举一个例子加深理解。"},
    {"接下来进入本章的重点部分。"},
    {"把前面的内容串起来看，思路就清晰了。"},
    {"一个小技巧能帮你节省很多时间。"},
    {"检查一下边界条件是否满足。"},
    {"最后总结一下今天学到的要点。"},
    {"课后请完成对应的练习题。"},
};

} // namespace

class MockAsrEngine : public AsrEngine
{
public:
    QString id() const override { return QStringLiteral("mock"); }

    void requestCancel() override { m_cancel.store(true); }
    void resetCancel() override { m_cancel.store(false); }
    bool cancelRequested() const override { return m_cancel.load(); }

    QVector<Subtitle::Cue> run(const QString &mediaPath, qint64 durationMs,
                               const ProgressFn &progress, const CueFn &onCue) override
    {
        return runRange(mediaPath, 0, durationMs, progress, onCue);
    }

    QVector<Subtitle::Cue> runRange(const QString &mediaPath, qint64 startMs, qint64 durationMs,
                                    const ProgressFn &progress, const CueFn &onCue) override
    {
        Q_UNUSED(mediaPath);
        m_cancel.store(false);
        QVector<Subtitle::Cue> cues;
        if (durationMs <= 0)
            return cues;

        constexpr int kPhraseCount = static_cast<int>(sizeof(kPhrases) / sizeof(MockPhrase));
        const qint64 endMs = startMs + durationMs;

        // 模拟耗时：与窗口时长弱相关且设上限（实时字幕窗口要求够快）
        const int simMs = qBound(120, static_cast<int>(durationMs / 60), 900);
        const qint64 tickMs = qMax<qint64>(3, simMs / 20);

        auto report = [&progress](int pct, const QString &step) {
            if (progress)
                progress(qBound(0, pct, 100), step);
        };

        report(0, QStringLiteral("提取音频"));
        sleepTicks(tickMs);
        report(30, QStringLiteral("音频提取完成"));

        // 窗口内约每 3~5 秒生成一条示例字幕（绝对时间）
        const int target = qBound(1, static_cast<int>(durationMs / 3600), 40);
        const qint64 avgLen = durationMs / target;
        const int seed = static_cast<int>(startMs / 1000);
        qint64 t = startMs;
        for (int i = 0; i < target; ++i) {
            if (m_cancel.load())
                return {};
            report(30 + (i + 1) * 70 / target, QStringLiteral("语音识别"));
            sleepTicks(tickMs);

            const MockPhrase &ph = kPhrases[(seed + i) % kPhraseCount];
            Subtitle::Cue cue;
            cue.start = t;
            cue.end = (i == target - 1) ? endMs : qMin(t + avgLen, endMs);
            cue.text = QString::fromUtf8(ph.text);
            // 关键词交给用户手动维护，不自动填充
            cues << cue;
            if (onCue)
                onCue(cue); // 边生成边回传，供实时叠加
            t = cue.end;
        }
        report(100, QStringLiteral("语音识别完成"));
        return cues;
    }

private:
    static void sleepTicks(qint64 tickMs)
    {
        qint64 remain = tickMs;
        constexpr qint64 chunk = 5;
        while (remain > 0) {
            QThread::msleep(static_cast<unsigned long>(qMin(chunk, remain)));
            remain -= chunk;
        }
    }

    std::atomic<bool> m_cancel{false};
};

QString resolveAsrEngineId()
{
    // 引擎选择：asr/engine = auto(默认) / sensevoice / mock。
    // auto/sensevoice 均落到 SenseVoice（whisper 引擎已移除）；SenseVoice 缺失时
    // 由 SenseVoiceEngine 在运行时给出明确的“未就绪”提示。
    QSettings s;
    if (s.value(QStringLiteral("asr/engine")).toString().trimmed()
        == QStringLiteral("mock"))
        return QStringLiteral("mock");
    return QStringLiteral("sensevoice");
}

AsrEngine *createAsrEngine()
{
    const QString id = resolveAsrEngineId();
    if (id == QStringLiteral("mock"))
        return new MockAsrEngine;
    return new SenseVoiceEngine;
}

bool asrEngineReady(QString *whyNot)
{
    if (resolveAsrEngineId() == QStringLiteral("mock"))
        return true;
    return senseVoiceEngineReady(whyNot);
}

void asrStartupCleanup()
{
    AsrHelpers::cleanupStaleTempArtifacts(); // 临时目录：切片/半截缓存 .part
    senseVoiceSweepStaleSlices();            // 模型目录：切片优先落点
}
