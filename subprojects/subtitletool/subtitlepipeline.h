// ===== 子项目「知映字幕」核心编排：视频 → 抓取音频 → SenseVoice 整片识别 → AI 校对 → 烧录/写 .srt =====
//        管线层与 UI 解耦（纯信号上抛），拖拽窗口 / 命令行 argv 两个入口共用同一条管线。
//        复用主程序组件（与主程序同源编译，不复制代码）：
//          · AsrHelpers::ensureCachedWav —— 整片 16k 音频缓存（=「抓取音频」阶段，与主程序缓存互通）
//          · AsrEngine::run —— SenseVoice 引擎（内部自带 45s 分窗 + 跨界合并 + 进度）
//          · TextPolisher —— 云端 GLM 字幕校对（仅在线；护栏/解析全保留）
//          · SubtitleStore —— 校对结果写回通道（TextPolisher 按行号原位替换文本）
//          · Subtitle::toSrt —— SRT 写出
//        线程模型：识别/音频抽取在 QtConcurrent 工作线程（回调经信号跨线程回主线程）；
//        校对在主线程由 chunkFinished 信号驱动逐块串行推进（与 TaskManager::beginPolish 同模式）。
#ifndef SUBTITLEPIPELINE_H
#define SUBTITLEPIPELINE_H

#include "asrengine.h"
#include "generationguard.h"
#include "subtitletypes.h"

#include <QAtomicInt>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QVector>

class TextPolisher;
class SubtitleTranslator;

class SubtitlePipeline : public QObject
{
    Q_OBJECT
public:
    explicit SubtitlePipeline(QObject *parent = nullptr);
    ~SubtitlePipeline() override;

    // 译文语言代码（zh/en/ja/ko；"off" 或空 = 不翻译，输出单语）。
    // 对后续开始处理的文件生效（识别语言走共享键 asr/language，由窗口侧写入）。
    void setTargetLang(const QString &code) { m_targetLang = code; }
    // 输出模式（窗口下拉写入，键 subtool/outputMode 默认烧录）：
    // true = 识别/优化/翻译完成后把字幕烧进视频（额外产出 <名>_烧录.mp4）；false = 仅 .srt
    void setOutputMode(bool burnVideo) { m_burnVideo = burnVideo; }
    // 烧录字体（窗口下拉写入；与预览面板共用同一值，保证预览=成品）
    void setBurnFont(const QString &family) { m_burnFont = family; }
    // 烧录字号基准 px（主程序口径 22；烧录时按画面高度 PlayResY=288 等比换算）
    void setBurnFontSize(int px) { m_burnFontSize = px; }

    // 追加待处理视频（绝对路径化；已在队列/正在处理的自动去重）。空闲时立即开跑。
    void enqueue(const QStringList &videoPaths);
    // 清空排队中的文件（正在处理的不受影响）
    void clearQueue();
    // 取消当前文件：识别中 → 引擎中止（已出字幕丢弃）；校对中 → 丢弃在途块；队列继续下一个
    void cancelCurrent();
    // 清空排队 + 取消当前（程序退出前用）
    void stopAll();

    bool isBusy() const { return !m_current.isEmpty(); }
    QString currentVideo() const { return m_current; }
    int pendingCount() const { return m_queue.size(); }

signals:
    void fileStarted(const QString &path);
    void fileStage(const QString &path, const QString &text); // 阶段说明（抓音频/识别/优化…）
    void fileProgress(const QString &path, int percent);      // 0~100；-1 = 不确定（忙碌指示）
    void fileNote(const QString &path, const QString &note);  // 附加说明（回退本地/跳过优化等）
    // 成稿 srt 一写出就发（烧录阶段开始前）：预览面板据此"实时演示"——不等整片烧录完
    void srtReady(const QString &path, const QString &srtPath);
    // videoOut = 烧录模式成功时的成品视频路径（仅 srt 模式/失败时为空）
    void fileFinished(const QString &path, bool ok, const QString &message,
                      const QString &srtPath, const QString &videoOut = QString());
    void queueChanged();

private:
    enum class Stage
    {
        Idle,
        Preparing,   // 探测时长/分辨率 + 无音轨预检 + 抓取整片音频缓存
        Recognizing, // SenseVoice 整片识别（工作线程）
        Polishing,   // AI 校对（45 条/块，信号驱动串行）
        Translating, // 云端翻译成目标语言（双语字幕第二行，45 条/块串行）
        Burning      // 字幕烧录：ffmpeg 全片重编码（烧录输出模式）
    };

    // 准备阶段（工作线程）的结果
    struct PrepResult
    {
        bool ok = false;
        qint64 durationMs = 0;
        int height = 0; // 画面高度（烧录字号换算用；0 = 探测失败，按 720 兜底）
        QString error;
    };

    void processNext();
    void beginFile(const QString &path);
    void startRecognition(qint64 durationMs);
    void startPolish();
    void pumpPolish();
    void startTranslate();
    void writeSrt(bool polished);
    void startBurn(const QString &srtPath);
    void onBurnFinished(int code, QProcess::ExitStatus status);
    void finishFile(bool ok, const QString &message, const QString &srtPath = QString(),
                    const QString &videoOut = QString());

    QStringList m_queue;
    QString m_current;
    Stage m_stage = Stage::Idle;
    bool m_cancelRequested = false;
    GenerationGuard m_gen; // 迟到回调守卫：取消/收尾后作废该文件所有在途回调
    AsrEngine *m_engine = nullptr;        // 每文件新建（run 入口不重置取消标志，跨文件复用会串扰）
    TextPolisher *m_polisher = nullptr;
    SubtitleTranslator *m_translator = nullptr;

    QString m_targetLang = QStringLiteral("zh"); // 译文语言（窗口下拉写入，见 setTargetLang）
    bool m_burnVideo = true;              // 输出模式：识别后是否烧录（窗口下拉写入）
    QString m_burnFont;                   // 烧录字体族（窗口下拉写入，预览共用）
    int m_burnFontSize = 22;              // 烧录字号基准 px（窗口数字框写入，主程序同默认）
    bool m_polishRan = false;             // 本文件校对阶段是否真正跑过（写文案用）
    QVector<Subtitle::Cue> m_finalCues;   // 翻译合并后的成稿（m_hasFinalCues 时 writeSrt 用它）
    bool m_hasFinalCues = false;
    int m_translatedCount = 0;            // 拿到译文的条数（双语行数）

    qint64 m_lastProgressEmitMs = 0;      // 识别进度节流（仅识别工作线程访问）
    QAtomicInt m_cueTick{0};              // 识别线程逐条计数（跨线程原子）

    // 烧录阶段状态（QProcess 信号驱动；字体/模式见上）
    qint64 m_durationMs = 0;              // 当前文件时长（进度换算用，beginFile 时记录）
    int m_videoHeight = 0;                // 当前文件画面高度（字号换算）
    QString m_finishMsg;                  // writeSrt 生成的完成文案（烧录成功时沿用）
    QProcess *m_burnProc = nullptr;       // 跨文件复用（烧录 ffmpeg）
    QByteArray m_burnProgBuf;             // -progress pipe:1 累积缓冲（勿 readAll 抢占）
    QString m_burnOutPath;                // <名>_烧录.mp4（.part 改名目标）

    // AI 校对状态（45 条/块 + 2 块在途，2026-11-10 提速定案；与云端闸并发上限一致）
    QVector<QVector<Subtitle::Cue>> m_polishQueue;
    int m_polishBlockDone = 0;
    int m_polishBlockTotal = 0;
    int m_polishInFlight = 0;
    int m_polishChanged = 0;
    int m_polishCueCount = 0;
};

#endif // SUBTITLEPIPELINE_H
