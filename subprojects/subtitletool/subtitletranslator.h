// ===== 云端字幕翻译器：把识别/校对后的字幕按块翻译成目标语言（双语字幕的第二行）=====
//        通道：在线 OpenAI 兼容 API（默认智谱 glm-4-flash-250414，免费）——本地 Qwen 1.5B
//        翻译质量不可用，故不设本地回退；失败逐块降级为「保留原声单语」，不阻断整片。
//        协议与 TextPolisher 同构：编号行提示词 + LlmUtils::parseNumberedLines 解析
//        （含合并行恢复）；解析全空 / 网络失败各自动重试一次，仍失败该块降级。
//        常驻主线程（QNetworkAccessManager 线程约束）；请求入云端并发闸（queueIfBusy），
//        与主程序共享免费 Key 的并发红线保护。
#ifndef SUBTITLETEANSLATOR_H
#define SUBTITLETEANSLATOR_H

#include "generationguard.h"
#include "subtitletypes.h"

#include <QPointer>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>

#include <atomic>
#include <memory>

class QNetworkReply;

class SubtitleTranslator : public QObject
{
    Q_OBJECT
public:
    explicit SubtitleTranslator(QObject *parent = nullptr);
    ~SubtitleTranslator() override;

    // 已配置在线 API Key 即可用（翻译只走云端）
    static bool available();

    // 目标语言代码 → 提示词/提示文案用的语言名（zh/en/ja/ko，其他按中文处理）
    static QString targetLangName(const QString &code);
    // 粗略语言猜测（zh/en/ja/ko；样本不足/混杂时返回空）——供「内容已是目标语言则跳过翻译」短路
    static QString guessSourceLang(const QVector<Subtitle::Cue> &cues);

    // 全片按块串行翻译。finished 恰好发一次（stop 后不发）；translations 与 cues 等长，
    // 空串 = 该条无译文（调用方保留原声单语）；translatedCount = 实际拿到译文的条数。
    void translateAsync(const QString &path, const QVector<Subtitle::Cue> &cues,
                        const QString &targetLang);
    // 作废在途请求与排队块（静默中止，不再发任何信号）
    void stop();

signals:
    void chunkProgress(const QString &path, int done, int total);
    // 某块重试后仍失败 → 该块保留原声单语（供状态栏降级说明）
    void chunkFailed(const QString &path, int start, int count, const QString &reason);
    void finished(const QString &path, const QVector<QString> &translations,
                  int translatedCount);

private:
    void requestChunk(int chunkIdx);
    void adoptChunk(int chunkIdx, const QVector<QString> &lines);
    void chunkGaveUp(int chunkIdx, const QString &reason);
    void finishChunk();
    void pump();

    QString m_path;
    QVector<Subtitle::Cue> m_cues;
    QString m_targetName;       // 提示词用语言名
    QVector<int> m_chunkStarts; // 每块起始下标（块长 m_chunk）
    QVector<QString> m_translations;
    QVector<int> m_retryCount;  // 每块重试记账（解析全空/网络失败各一次；并发下必须逐块）
    int m_nextChunk = 0;        // 下一个待派发的块
    int m_inFlight = 0;         // 在途块数（并发上限 m_parallel，按模型档位）
    int m_chunk = 45;           // 每块条数（translateAsync 按模型档位赋值：免费 45/收费 90）
    int m_parallel = 2;         // 并发在途块数（translateAsync 按模型档位赋值：免费 2/收费 6）
    int m_chunkDone = 0;
    int m_translatedCount = 0;
    GenerationGuard m_gen;
    std::shared_ptr<std::atomic<bool>> m_cancelFlag; // 云端闸排队期间的撤回句柄
    QSet<QNetworkReply *> m_replies;
};

#endif // SUBTITLETEANSLATOR_H
