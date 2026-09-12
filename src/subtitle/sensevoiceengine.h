// ===== SenseVoice 引擎：阿里 FunAudioLLM 的非自回归 ASR(sherpa-onnx 封装)。
//        中文准确率高于同体积 Whisper，CPU 实测 RTF≈0.03(约30倍实时)，
//        CLI 直出逐 token 时间戳 —— 字幕切句既快又准。接口与 WhisperEngine 完全一致，
//        由工厂(见 whisperengine.cpp)按可用性自动选择。
#ifndef SENSEVOICEENGINE_H
#define SENSEVOICEENGINE_H

#include <atomic>
#include <QString>

#include "whisperengine.h"

class SenseVoiceEngine : public WhisperEngine
{
public:
    QString id() const override { return QStringLiteral("sensevoice"); }
    QString displayName() const override
    {
        return QStringLiteral("SenseVoice(本地,中文增强)");
    }

    void requestCancel() override { m_cancel.store(true); }
    void resetCancel() override { m_cancel.store(false); }
    bool cancelRequested() const override { return m_cancel.load(); }

    QVector<Subtitle::Cue> run(const QString &mediaPath, qint64 durationMs,
                               const ProgressFn &progress, const CueFn &onCue) override;
    QVector<Subtitle::Cue> runRange(const QString &mediaPath, qint64 startMs, qint64 durationMs,
                                    const ProgressFn &progress, const CueFn &onCue) override;

    // cli/模型是否齐备（工厂据此决定是否启用本引擎）
    static bool available(QString *whyNot = nullptr);

private:
    std::atomic<bool> m_cancel{false};
};

#endif // SENSEVOICEENGINE_H
