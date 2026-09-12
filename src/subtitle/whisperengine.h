// ===== 语音识别接口 + 模拟引擎：抽象音频转字幕能力，真实 Whisper 可后续替换实现，接口保持不变。
#ifndef WHISPERENGINE_H
#define WHISPERENGINE_H

#include "subtitletypes.h"

#include <QString>
#include <QVector>
#include <functional>

// ASR（语音转字幕）引擎抽象接口。
// 真实引擎（whisper.cpp / API）实现 run() 即可无缝替换，UI 侧不感知差异。
// run() 是同步阻塞函数，调用方务必放到工作线程（见 MainWindow 的生成流程）。
class WhisperEngine
{
public:
    using ProgressFn = std::function<void(int percent, const QString &stepName)>;
    // 实时回传：识别出/生成出一条字幕时即回调（供调用方边生成边叠加到播放画面）
    using CueFn = std::function<void(const Subtitle::Cue &cue)>;

    virtual ~WhisperEngine() = default;

    virtual QString id() const = 0;
    virtual QString displayName() const = 0;

    void setModelPath(const QString &path) { m_modelPath = path; }
    QString modelPath() const { return m_modelPath; }

    // 整段识别（0 ~ durationMs）。若返回空列表，则表示失败或用户取消。
    // onCue 可选：识别/生成到一条字幕时实时回调，供"边处理边叠加"。
    virtual QVector<Subtitle::Cue> run(const QString &mediaPath, qint64 durationMs,
                                       const ProgressFn &progress, const CueFn &onCue = {}) = 0;

    // 分段识别 [startMs, startMs + durationMs)，返回带绝对时间戳的字幕。
    // 供"锚定播放进度、分段跟读生成、拖动即中止重锚"场景。
    virtual QVector<Subtitle::Cue> runRange(const QString &mediaPath, qint64 startMs,
                                            qint64 durationMs, const ProgressFn &progress,
                                            const CueFn &onCue = {}) = 0;
    virtual void requestCancel() = 0;
    virtual void resetCancel() = 0;
    // 是否已请求取消（run 返回后仍可查询，供调用方区分“失败”与“被取消”）
    virtual bool cancelRequested() const = 0;

protected:
    QString m_modelPath;
};

// 引擎工厂：当前返回模拟引擎；接入真实 Whisper 时在这里替换实现。
WhisperEngine *createWhisperEngine();

// 依据 asr/engine 设置 + 引擎可用性，解析“当前将启用”的引擎 id（不创建实例）。
// 返回值与 WhisperEngine::id() 对齐：mock / sensevoice / whisper。
// 用于字幕生成时标记模型来源，及“再次生成字幕”时的一致性比较。
QString resolveAsrEngineId();

#endif // WHISPERENGINE_H
