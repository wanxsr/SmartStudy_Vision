// ===== 真实本地 ASR 引擎：把 whisper.cpp 的 whisper-cli 包装成 WhisperEngine。
//        调用方(主窗口/任务队列)零改动——仍是 createWhisperEngine() + run()。
//        流程：ffmpeg 抽 16kHz 单声道 wav → whisper-cli 中文识别 → 解析分段时间轴回填 Cue。
#ifndef WHISPERCLIENGINE_H
#define WHISPERCLIENGINE_H

#include <atomic>
#include <QString>

#include "whisperengine.h"

class WhisperCliEngine : public WhisperEngine
{
public:
    // 从 QSettings 读取 whisper-cli 与模型路径(见 whisperengine.cpp 工厂按"引擎模式"决定是否用它)
    WhisperCliEngine();

    QString id() const override { return QStringLiteral("whisper"); }
    QString displayName() const override { return QStringLiteral("本地 Whisper(whisper.cpp)"); }

    void requestCancel() override { m_cancel.store(true); }
    void resetCancel() override { m_cancel.store(false); }
    bool cancelRequested() const override { return m_cancel.load(); }

    QVector<Subtitle::Cue> run(const QString &mediaPath, qint64 durationMs,
                               const ProgressFn &progress, const CueFn &onCue) override;
    QVector<Subtitle::Cue> runRange(const QString &mediaPath, qint64 startMs, qint64 durationMs,
                                    const ProgressFn &progress, const CueFn &onCue) override;

private:
    QString m_cli; // whisper-cli 可执行文件路径(可空=自动在 PATH 找)
    std::atomic<bool> m_cancel{false};
};

#endif // WHISPERCLIENGINE_H
