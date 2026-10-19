// ===== SenseVoice 引擎：阿里 FunAudioLLM 的非自回归 ASR(sherpa-onnx 封装)。
//        中文准确率高于同体积 Whisper，CPU 实测 RTF≈0.03(约30倍实时)，
//        CLI 直出逐 token 时间戳 —— 字幕切句既快又准。接口与 AsrEngine 完全一致，
//        由工厂(见 asrengine.cpp)按可用性自动选择。
#ifndef SENSEVOICEENGINE_H
#define SENSEVOICEENGINE_H

#include <atomic>
#include <QString>

#include "asrengine.h"

class SenseVoiceEngine : public AsrEngine
{
public:
    QString id() const override { return QStringLiteral("sensevoice"); }

    void requestCancel() override { m_cancel.store(true); }
    void resetCancel() override { m_cancel.store(false); }
    bool cancelRequested() const override { return m_cancel.load(); }

    QVector<Subtitle::Cue> run(const QString &mediaPath, qint64 durationMs,
                               const ProgressFn &progress, const CueFn &onCue) override;
    QVector<Subtitle::Cue> runRange(const QString &mediaPath, qint64 startMs, qint64 durationMs,
                                    const ProgressFn &progress, const CueFn &onCue) override;

private:
    std::atomic<bool> m_cancel{false};
};

// cli/模型/词表是否齐备（识别入口的一次性就绪预检）；whyNot 返回缺什么的说明。
bool senseVoiceEngineReady(QString *whyNot = nullptr);

// 清扫模型目录里崩溃遗留的窗口切片（切片优先落点=模型目录）。启动时调用一次。
void senseVoiceSweepStaleSlices();

#endif // SENSEVOICEENGINE_H
