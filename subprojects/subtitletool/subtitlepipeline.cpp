#include "subtitlepipeline.h"

#include "apiconfigstore.h"
#include "asrhelpers.h"
#include "fontlibrary.h"
#include "llmutils.h"
#include "logger.h"
#include "mediautils.h"
#include "processregistry.h"
#include "settingsdialog.h"
#include "subtitlestore.h"
#include "subtitletranslator.h"
#include "textpolisher.h"
#include "videoburner.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QProcess>
#include <QtConcurrent>

namespace {

// 在线 API 配置完整性：地址/Key/模型名三项都必须由用户在「API 设置…」显式保存
// （2026-11-10 用户定案"不设默认值"；配置落 SQLite，见 apiconfigstore）。
// 缺任一项时校对/翻译整体跳过并提示补齐，而不是悄悄落到默认端点。
// 必须是函数、每次现读库——若写成启动期求值的常量，会在迁移执行前拿到恒 false。
bool llmApiConfigComplete()
{
    return ApiConfigStore::isComplete();
}

// 输出 SRT 路径：与视频同目录同名（同名已存在则覆盖——"工具"语义，以最新识别稿为准）
QString srtPathFor(const QString &videoPath)
{
    const QFileInfo fi(videoPath);
    return QDir(fi.absolutePath()).absoluteFilePath(fi.completeBaseName()
                                                    + QStringLiteral(".srt"));
}

} // namespace

SubtitlePipeline::SubtitlePipeline(QObject *parent)
    : QObject(parent)
    // 烧录字体默认内置思源黑体（FontLibrary::load 在 main 启动时已注册）；窗口下拉会覆盖
    , m_burnFont(FontLibrary::defaultFamily())
{
}

SubtitlePipeline::~SubtitlePipeline()
{
    // 停止校对与识别（程序退出序：main 里先 stopAll → ProcessRegistry::killAll，
    // 工作线程的 ffmpeg/sherpa 进程被杀后 run/ensureCachedWav 会很快返回）
    if (m_polisher)
        m_polisher->stop();
    if (m_engine)
        m_engine->requestCancel();
}

void SubtitlePipeline::enqueue(const QStringList &videoPaths)
{
    for (const QString &raw : videoPaths) {
        const QString path = QFileInfo(raw).absoluteFilePath();
        if (!QFileInfo::exists(path))
            continue;
        if (path == m_current || m_queue.contains(path))
            continue; // 正在处理/已在排队：去重
        m_queue << path;
        Logger::instance().info(QStringLiteral("字幕管线入队：") + path);
    }
    emit queueChanged();
    if (m_stage == Stage::Idle)
        processNext();
}

void SubtitlePipeline::clearQueue()
{
    if (m_queue.isEmpty())
        return;
    m_queue.clear();
    Logger::instance().info(QStringLiteral("字幕管线：已清空排队文件"));
    emit queueChanged();
}

void SubtitlePipeline::cancelCurrent()
{
    if (m_current.isEmpty())
        return;
    m_cancelRequested = true;
    Logger::instance().info(QStringLiteral("字幕管线：请求取消当前文件 ") + m_current);
    switch (m_stage) {
    case Stage::Preparing:
        // 工作线程可能阻塞在 ffmpeg 上（ensureCachedWav 无法中途打断）；
        // 各步骤间会检查取消标志尽快退出，返回后由 finished 回调统一收尾
        break;
    case Stage::Recognizing:
        // 引擎内为原子标志，工作线程每 200ms 轮询一次：杀 sherpa 进程并丢弃全部进度
        if (m_engine)
            m_engine->requestCancel();
        break;
    case Stage::Polishing:
        // 被作废的块不发 chunkFinished，须在这里直接收尾（队列继续下一个）
        m_polisher->stop();
        finishFile(false, QStringLiteral("已取消"));
        return;
    case Stage::Translating:
        // 同校对：被作废的请求不再回调，直接收尾
        m_translator->stop();
        finishFile(false, QStringLiteral("已取消"));
        return;
    case Stage::Burning:
        // 杀烧录 ffmpeg；finished 回调见 m_cancelRequested 后统一收尾（清 .part + 下一文件）
        if (m_burnProc && m_burnProc->state() != QProcess::NotRunning)
            m_burnProc->kill();
        break;
    case Stage::Idle:
        break;
    }
}

void SubtitlePipeline::stopAll()
{
    m_queue.clear();
    if (m_stage != Stage::Idle)
        cancelCurrent();
    emit queueChanged();
}

void SubtitlePipeline::processNext()
{
    if (m_stage != Stage::Idle)
        return;
    if (m_queue.isEmpty()) {
        emit queueChanged();
        return;
    }
    beginFile(m_queue.takeFirst());
}

void SubtitlePipeline::beginFile(const QString &path)
{
    m_current = path;
    m_stage = Stage::Preparing;
    m_cancelRequested = false;
    m_cueTick.storeRelaxed(0);
    m_polishRan = false;
    m_hasFinalCues = false;
    m_translatedCount = 0;
    m_finalCues.clear();
    emit fileStarted(path);
    emit fileStage(path, QStringLiteral("准备：探测媒体信息…"));
    emit fileProgress(path, -1);

    // 主线程快检：引擎未就绪 / ffmpeg 缺失直接给可行动的指引，不空转工作线程
    QString whyNot;
    if (!asrEngineReady(&whyNot)) {
        finishFile(false, QStringLiteral("识别引擎未就绪：") + whyNot);
        return;
    }
    if (MediaUtils::findFfmpeg().isEmpty()) {
        finishFile(false, QStringLiteral(
                              "找不到 ffmpeg，无法抽取音频（可设环境变量 FFMPEG_BIN 指向 ffmpeg.exe）"));
        return;
    }

    // 准备阶段（工作线程）：时长探测 → 无音轨预检 → 整片音频缓存。
    // ensureCachedWav 与主程序共用同一缓存键（路径|大小|mtime），识别过的视频直接复用。
    const int gen = m_gen.next();
    const QString ff = MediaUtils::findFfmpeg();
    auto *watcher = new QFutureWatcher<PrepResult>(this);
    connect(watcher, &QFutureWatcher<PrepResult>::finished, this,
            [this, watcher, gen, path] {
                watcher->deleteLater();
                if (!m_gen.isValid(gen) || path != m_current)
                    return; // 已取消/已收尾：迟到结果作废
                if (m_cancelRequested) {
                    finishFile(false, QStringLiteral("已取消"));
                    return;
                }
                const PrepResult r = watcher->result();
                if (!r.ok) {
                    // 准备失败落日志：UI 报"详见 zhiying.log"就必须真有据可查（此前
                    // 音频抽取的静默失败只发界面，日志里查无此事）
                    Logger::instance().warn(QStringLiteral("字幕管线：准备失败 %1：%2")
                                                .arg(QFileInfo(path).fileName(), r.error));
                    finishFile(false, r.error);
                    return;
                }
                m_durationMs = r.durationMs;
                m_videoHeight = r.height;
                startRecognition(r.durationMs);
            });
    watcher->setFuture(QtConcurrent::run([this, path, ff]() -> PrepResult {
        PrepResult r;
        // 一次 ffmpeg -i 同时拿时长 + 画面高度（高度供烧录字号换算；失败按 720 兜底）
        const VideoBurn::MediaInfo info = VideoBurn::probeMedia(path);
        r.durationMs = info.durationMs;
        r.height = info.height;
        if (m_cancelRequested)
            return r;
        if (r.durationMs <= 0) {
            r.error = QStringLiteral("无法探测视频时长（不是有效的媒体文件，或 ffmpeg 失败）");
            return r;
        }
        if (!AsrHelpers::hasAudioStream(path, ff)) {
            r.error = QStringLiteral("该视频没有音频轨，无法识别字幕");
            return r;
        }
        if (m_cancelRequested)
            return r;
        // 抓取音频：整片转 16k 单声道 wav 缓存到临时目录（后续识别窗口秒级切片）
        emit fileStage(path, QStringLiteral("抓取音频：抽取 16k 单声道缓存…"));
        QString extractErr;
        if (AsrHelpers::ensureCachedWav(path, r.durationMs, &extractErr).isEmpty()) {
            r.error = QStringLiteral("音频抽取失败%1")
                          .arg(extractErr.isEmpty()
                                   ? QString()
                                   : QStringLiteral("：%1").arg(extractErr));
            // 写盘被系统拒绝（2026-11-12 实测定案）：新构建程序的进程启动后被安全
            // 机制拦截其进程树的所有文件写入（进程内重试无效，进程退出即恢复）。
            // 给用户可行动的指引，而不是只指向日志——此刻日志多半也被同一拦截挡住
            if (extractErr.contains(QStringLiteral("denied"), Qt::CaseInsensitive)
                || extractErr.contains(QStringLiteral("拒绝访问")))
                r.error += QStringLiteral(
                    "——写入被系统拒绝：很可能是新构建程序首次运行被安全软件临时拦截，"
                    "请稍候重新入队再试一次（第二次运行即恢复）；也可将程序目录加入"
                    "安全软件信任区/排除项");
            return r;
        }
        r.ok = true;
        return r;
    }));
}

void SubtitlePipeline::startRecognition(qint64 durationMs)
{
    const QString path = m_current;
    m_stage = Stage::Recognizing;
    emit fileStage(path, QStringLiteral("语音识别中…"));
    emit fileProgress(path, 0);

    // 每个文件新建引擎实例：run 入口不重置取消标志（分窗间依赖），跨文件复用会串扰
    m_engine = createAsrEngine();
    if (!m_engine) {
        finishFile(false, QStringLiteral("识别引擎创建失败"));
        return;
    }

    const int gen = m_gen.current();
    auto *watcher = new QFutureWatcher<QVector<Subtitle::Cue>>(this);
    connect(watcher, &QFutureWatcher<QVector<Subtitle::Cue>>::finished, this,
            [this, watcher, gen, path] {
                watcher->deleteLater();
                if (!m_gen.isValid(gen) || path != m_current)
                    return;
                const bool cancelled =
                    m_cancelRequested || (m_engine && m_engine->cancelRequested());
                const QVector<Subtitle::Cue> cues = watcher->result();
                if (m_engine) {
                    // AsrEngine 不是 QObject：此刻工作线程已收工，主线程直接 delete 安全
                    delete m_engine;
                    m_engine = nullptr;
                }
                if (cancelled) {
                    finishFile(false, QStringLiteral("已取消"));
                    return;
                }
                if (cues.isEmpty()) {
                    finishFile(false,
                               QStringLiteral("识别完成但没有产出字幕（全片静音？详见 zhiying.log）"));
                    return;
                }
                // 识别稿入存储：TextPolisher 的写回通道就是 SubtitleStore，
                // 校对按行号原位替换文本、不动时间轴
                SubtitleStore::instance().setCues(path, cues);
                SubtitleStore::instance().setSubtitleModel(path, resolveAsrEngineId());
                startPolish();
            });
    watcher->setFuture(QtConcurrent::run([this, path, durationMs]() {
        return m_engine->run(
            path, durationMs,
            // 进度回调（识别线程）：引擎进度 20~100 映射到整体 12~50，
            // 400ms 节流避免信号风暴（整体刻度：抓音频≈12%，优化 50~62、翻译 62~74、
            // 烧录 76~100——烧录是全片重编码、通常最耗时，留最大区间）
            [this, path](int percent, const QString &) {
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (now - m_lastProgressEmitMs < 400 && percent < 100)
                    return;
                m_lastProgressEmitMs = now;
                const int overall = 12 + qBound(0, (percent - 20) * 38 / 80, 38);
                emit fileProgress(path, overall);
            },
            // 逐条回调（识别线程）：每 20 条刷新一次阶段文字，给用户"在出字"的实感
            [this, path](const Subtitle::Cue &) {
                const int n = m_cueTick.fetchAndAddRelaxed(1) + 1;
                if (n % 20 == 0)
                    emit fileStage(path,
                                   QStringLiteral("语音识别中…已出 %1 条字幕").arg(n));
            });
    }));
}

void SubtitlePipeline::startPolish()
{
    const QString path = m_current;
    m_stage = Stage::Polishing;
    if (!m_polisher) {
        m_polisher = new TextPolisher(this);
        // 通道上限按模型档位（免费 2 / 收费 6，云端闸 tierCap 同步联动）
        m_polisher->setChannelCap(LlmUtils::cloudMaxInFlight());
        // 每块流程结束（成功/对齐失败都发）释放一个槽位并补位；被 stop 作废的块不发，
        // 由取消路径直接收尾——双保险守卫（阶段 + 路径）拦迟到信号串扰
        connect(m_polisher, &TextPolisher::chunkFinished, this,
                [this](const QString &p, int changed) {
                    if (m_stage != Stage::Polishing || p != m_current)
                        return;
                    m_polishChanged += changed;
                    ++m_polishBlockDone;
                    --m_polishInFlight;
                    pumpPolish();
                });
        connect(m_polisher, &TextPolisher::onlineDown, this,
                [this](const QString &p) {
                    if (p != m_current)
                        return;
                    emit fileNote(p, QStringLiteral(
                                         "在线校对失败，本轮余下块保留原文（冷却期满重试在线）"));
                });
    }
    if (!llmApiConfigComplete()) {
        // 校对仅在线；配置不完整（无隐藏默认值）时跳过校对，仍走翻译阶段——
        // 由其统一给出同口径的降级说明
        const QString note = QStringLiteral(
            "在线 API 未配置完整（API 地址 / Key / 模型名），跳过 AI 优化"
            "（可在「API 设置…」中补齐）");
        emit fileNote(path, note);
        Logger::instance().warn(QStringLiteral("字幕管线：") + note);
        startTranslate();
        return;
    }
    // 整片分块（按模型档位：免费 45 条/块 + 2 并发——glm-4-flash 输出 token 上限内
    // 的安全打包值；收费 90 条/块 + 6 并发逼近上限，输出预算同步放宽 8K）
    const int kChunk = LlmUtils::cloudTierPaid() ? 90 : 45;
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    m_polishQueue.clear();
    for (int i = 0; i < cues.size(); i += kChunk)
        m_polishQueue.append(cues.mid(i, kChunk));
    m_polishCueCount = cues.size();
    m_polishBlockDone = 0;
    m_polishBlockTotal = m_polishQueue.size();
    m_polishInFlight = 0;
    m_polishChanged = 0;
    m_polishRan = true;
    pumpPolish();
}

void SubtitlePipeline::pumpPolish()
{
    if (m_stage != Stage::Polishing)
        return;
    const int kPolishParallel = LlmUtils::cloudMaxInFlight(); // 与云端闸并发上限一致
    while (m_polishInFlight < kPolishParallel && !m_polishQueue.isEmpty()) {
        const QVector<Subtitle::Cue> chunk = m_polishQueue.takeFirst();
        ++m_polishInFlight;
        emit fileStage(m_current, QStringLiteral("AI 优化字幕（块 %1/%2）…")
                                      .arg(qMin(m_polishBlockDone + m_polishInFlight,
                                                m_polishBlockTotal))
                                      .arg(m_polishBlockTotal));
        emit fileProgress(m_current,
                          50 + m_polishBlockDone * 12 / qMax(1, m_polishBlockTotal)); // 50~62%
        m_polisher->polishAsync(m_current, chunk);
    }
    if (m_polishInFlight == 0 && m_polishQueue.isEmpty()) {
        Logger::instance().info(QStringLiteral("字幕管线：AI 校对完成，修正 %1 处")
                                    .arg(m_polishChanged));
        startTranslate(); // 校对完毕 → 翻译阶段（按译文设置短路或执行）
    }
}

void SubtitlePipeline::startTranslate()
{
    const QString path = m_current;
    const QString target = m_targetLang;
    const bool wantTranslate = !target.isEmpty() && target != QStringLiteral("off");
    if (!wantTranslate) {
        writeSrt(m_polishRan);
        return;
    }
    if (!llmApiConfigComplete()) {
        // 配置不完整：输出单语，不阻断（与校对同一把尺子——三项均需用户显式填写）
        emit fileNote(path, QStringLiteral(
                                "在线 API 未配置完整（API 地址 / Key / 模型名），"
                                "跳过翻译（输出单语字幕）——可在「API 设置…」中补齐"));
        writeSrt(m_polishRan);
        return;
    }
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    // 内容已是目标语言：直接短路（中文视频 + 译文中文是常态，省一次云端请求）
    const QString guessed = SubtitleTranslator::guessSourceLang(cues);
    if (!guessed.isEmpty() && guessed == target) {
        emit fileNote(path, QStringLiteral("内容已是%1，跳过翻译（输出单语字幕）")
                                .arg(SubtitleTranslator::targetLangName(target)));
        Logger::instance().info(QStringLiteral("字幕管线：内容已是目标语言 %1，跳过翻译")
                                    .arg(guessed));
        writeSrt(m_polishRan);
        return;
    }

    m_stage = Stage::Translating;
    m_hasFinalCues = true; // 成稿改为本地合并（原声行 + 译文行），不再直接用存储稿
    m_finalCues = cues;
    m_translatedCount = 0;
    emit fileStage(path, QStringLiteral("翻译字幕…"));
    emit fileProgress(path, 62);
    if (!m_translator) {
        m_translator = new SubtitleTranslator(this);
        // 双守卫（阶段 + 路径）拦迟到信号，同校对块推进
        connect(m_translator, &SubtitleTranslator::chunkProgress, this,
                [this](const QString &p, int done, int total) {
                    if (m_stage != Stage::Translating || p != m_current)
                        return;
                    emit fileStage(p, QStringLiteral("翻译字幕（块 %1/%2）…")
                                         .arg(done)
                                         .arg(total));
                    emit fileProgress(p, 62 + done * 12 / qMax(1, total)); // 62~74%
                });
        connect(m_translator, &SubtitleTranslator::chunkFailed, this,
                [this](const QString &p, int start, int, const QString &reason) {
                    if (p != m_current)
                        return;
                    emit fileNote(p, QStringLiteral("第 %1 条起的一段翻译失败（%2），该段保留原声单语")
                                        .arg(start + 1)
                                        .arg(reason));
                });
        connect(m_translator, &SubtitleTranslator::finished, this,
                [this](const QString &p, const QVector<QString> &translations, int count) {
                    if (m_stage != Stage::Translating || p != m_current)
                        return;
                    // 双语合并：有译文的条目改为两行（原声行 + 译文行），SRT 原生支持多行
                    for (int i = 0; i < m_finalCues.size() && i < translations.size(); ++i) {
                        if (!translations.at(i).isEmpty())
                            m_finalCues[i].text = m_finalCues.at(i).text
                                                  + QStringLiteral("\n")
                                                  + translations.at(i);
                    }
                    m_translatedCount = count;
                    writeSrt(m_polishRan);
                });
    }
    m_translator->translateAsync(path, cues, target);
}

void SubtitlePipeline::writeSrt(bool polished)
{
    const QString path = m_current;
    // 翻译阶段起成稿改为本地合并（双语）；未走翻译时仍是存储里的（校对后）识别稿
    const QVector<Subtitle::Cue> cues =
        m_hasFinalCues ? m_finalCues : SubtitleStore::instance().cues(path);
    if (cues.isEmpty()) {
        finishFile(false, QStringLiteral("字幕为空"));
        return;
    }
    const QString srtPath = srtPathFor(path);
    QFile f(srtPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        finishFile(false, QStringLiteral("无法写入字幕文件：%1").arg(srtPath));
        return;
    }
    f.write(Subtitle::toSrt(cues));
    f.close();

    // 如实汇报：修正 0 条 = 本就干净，不假装"已优化"；译文 0 条 = 翻译未执行/全失败
    QString msg;
    if (m_hasFinalCues && m_translatedCount > 0) {
        msg = QStringLiteral("完成：%1 条双语字幕（译文 %2 条）")
                  .arg(cues.size())
                  .arg(m_translatedCount);
        if (polished && m_polishChanged > 0)
            msg += QStringLiteral("，AI 优化修正 %1 处").arg(m_polishChanged);
    } else if (m_hasFinalCues) {
        msg = QStringLiteral("完成：%1 条字幕（翻译不可用/已跳过，输出单语）").arg(cues.size());
    } else if (polished) {
        msg = m_polishChanged > 0
            ? QStringLiteral("完成：%1 条字幕，AI 优化修正 %2 处")
                  .arg(cues.size())
                  .arg(m_polishChanged)
            : QStringLiteral("完成：%1 条字幕，AI 校对未发现需要修正的内容")
                  .arg(cues.size());
    } else {
        msg = QStringLiteral("完成：%1 条字幕（未经 AI 优化）").arg(cues.size());
    }
    Logger::instance().info(QStringLiteral("字幕管线：") + msg
                            + QStringLiteral(" → ") + srtPath);
    // 成稿一出就上抛：预览面板拿 8 秒片段"实时演示"烧录效果——用户看过预览、
    // 在界面点「烧录成片」后才走 Burning（burnNow），不再自动烧录
    emit srtReady(path, srtPath);
    finishFile(true, msg, srtPath);
}

// ===== 用户确认后的按需烧录：把已有成稿 srt 烧进视频画面（与预览共用 VideoBurn 滤镜）=====
bool SubtitlePipeline::burnNow(const QString &videoPath)
{
    if (m_stage != Stage::Idle)
        return false; // 管线忙（识别/烧录进行中）：按钮本应禁用，双保险
    const QString path = QFileInfo(videoPath).absoluteFilePath();
    const QString srt = srtPathFor(path);
    if (!QFileInfo::exists(srt))
        return false; // 无成稿
    m_current = path;
    m_stage = Stage::Burning;
    m_cancelRequested = false;
    emit fileStarted(path);
    emit fileStage(path, QStringLiteral("烧录字幕：探测画面高度…"));
    emit fileProgress(path, -1);
    const int gen = m_gen.next();
    auto *watcher = new QFutureWatcher<VideoBurn::MediaInfo>(this);
    connect(watcher, &QFutureWatcher<VideoBurn::MediaInfo>::finished, this,
            [this, watcher, gen, path, srt] {
        watcher->deleteLater();
        if (!m_gen.isValid(gen) || m_stage != Stage::Burning)
            return; // 已取消/已收尾
        if (m_cancelRequested) {
            finishFile(false, QStringLiteral("已取消"));
            return;
        }
        const VideoBurn::MediaInfo info = watcher->result();
        m_durationMs = info.durationMs; // 进度换算用
        m_videoHeight = info.height;    // 烧录字号换算用（失败 0 → 720 兜底）
        startBurn(path, srt);
    });
    watcher->setFuture(QtConcurrent::run([path]() {
        return VideoBurn::probeMedia(path);
    }));
    return true;
}

// 烧录执行：ffmpeg 全片重编码。输出 <名>_烧录.mp4：显式 -f mp4 支持 .part 中间名 +
// 完成后原子改名（ffmpeg 靠扩展名猜封装格式，.part 会报 "Unable to choose an output
// format"，见主程序降噪第十一轮教训）。-progress pipe:1 解析 out_time_us 报百分比；
// stderr 缓冲只在失败时整体取尾部。
void SubtitlePipeline::startBurn(const QString &path, const QString &srtPath)
{
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty()) {
        finishFile(false, QStringLiteral("烧录失败：找不到 ffmpeg（字幕已写出：")
                              + srtPath + QStringLiteral("）"));
        return;
    }
    emit fileStage(path, QStringLiteral("烧录字幕：全片重编码…"));
    emit fileProgress(path, 0);
    m_burnOutPath = VideoBurn::burnedPathFor(path);
    const QString partPath = m_burnOutPath + QStringLiteral(".part");
    QFile::remove(partPath); // 上次中断的残件
    m_burnProgBuf.clear();

    const QStringList args = {
        QStringLiteral("-hide_banner"), QStringLiteral("-y"),
        QStringLiteral("-i"), path,
        QStringLiteral("-vf"), VideoBurn::buildBurnFilter(srtPath, m_burnFont, m_burnFontSize,
                                                          m_videoHeight),
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-preset"), QStringLiteral("veryfast"),
        QStringLiteral("-crf"), QStringLiteral("20"),
        QStringLiteral("-c:a"), QStringLiteral("aac"),
        QStringLiteral("-movflags"), QStringLiteral("+faststart"),
        QStringLiteral("-f"), QStringLiteral("mp4"),
        QStringLiteral("-nostats"),
        QStringLiteral("-progress"), QStringLiteral("pipe:1"),
        partPath,
    };

    if (!m_burnProc) {
        // 进程跨文件复用；进度回调里 m_current 即烧录中的文件
        m_burnProc = new QProcess(this);
        connect(m_burnProc, &QProcess::readyReadStandardOutput, this, [this] {
            m_burnProgBuf += m_burnProc->readAllStandardOutput();
            const qint64 us = VideoBurn::outTimeUsFromProgressBuf(m_burnProgBuf);
            if (us >= 0 && m_durationMs > 0) {
                const int elapsedMs = us / 1000;
                const int pct = qBound(0, elapsedMs * 100 / static_cast<int>(m_durationMs), 100);
                emit fileProgress(m_current, pct);
            }
        });
        connect(m_burnProc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) // 失败启动不会再发 finished，须在此收尾
                onBurnFinished(-1, QProcess::NormalExit);
        });
        connect(m_burnProc, &QProcess::finished, this,
                [this](int code, QProcess::ExitStatus st) { onBurnFinished(code, st); });
        ProcessRegistry::add(m_burnProc); // 关窗时补杀，防孤儿 ffmpeg 占 CPU
    }
    m_burnProc->setProperty("srtPath", srtPath);
    m_burnProc->start(ff, args);
}

void SubtitlePipeline::onBurnFinished(int code, QProcess::ExitStatus status)
{
    if (m_stage != Stage::Burning)
        return; // 迟到事件（已收尾/已切下一文件）：忽略
    const QString srtPath = m_burnProc ? m_burnProc->property("srtPath").toString() : QString();
    const QString partPath = m_burnOutPath + QStringLiteral(".part");

    if (m_cancelRequested) {
        // 用户取消：清残件收尾，srt 已写出不丢
        QFile::remove(partPath);
        finishFile(false, QStringLiteral("已取消"), srtPath);
        return;
    }
    if (status != QProcess::NormalExit || code != 0) {
        QString tail;
        if (m_burnProc)
            tail = QString::fromLocal8Bit(m_burnProc->readAllStandardError()).right(300);
        QFile::remove(partPath);
        Logger::instance().warn(QStringLiteral("字幕管线：烧录失败 code=%1：")
                                    .arg(code) + tail);
        finishFile(false, QStringLiteral("烧录字幕失败（%1）；字幕已写出：%2")
                              .arg(tail.isEmpty() ? QStringLiteral("ffmpeg 退出码 %1").arg(code)
                                                  : tail.simplified())
                              .arg(srtPath),
                   srtPath);
        return;
    }
    QFile::remove(m_burnOutPath); // 覆盖旧成品
    if (!QFile::rename(partPath, m_burnOutPath)) {
        finishFile(false, QStringLiteral("烧录完成但改名输出失败：%1").arg(m_burnOutPath),
                   srtPath);
        return;
    }
    Logger::instance().info(QStringLiteral("字幕管线：烧录完成 → ") + m_burnOutPath);
    finishFile(true, QStringLiteral("完成：烧录字幕视频已生成"), srtPath, m_burnOutPath);
}

void SubtitlePipeline::finishFile(bool ok, const QString &message, const QString &srtPath,
                                  const QString &videoOut)
{
    const QString path = m_current;
    m_gen.invalidate(); // 作废该文件所有在途回调（取消后的迟到结果不再收尾）
    m_stage = Stage::Idle;
    m_current.clear();
    m_polishQueue.clear();
    if (m_engine) {
        // 不变式：到这里的 m_engine 只可能是"识别从未启动/已由 watcher 收尾"两种状态
        //（识别中的取消走 requestCancel → watcher 回调收尾），直接 delete 安全
        delete m_engine;
        m_engine = nullptr;
    }
    emit fileFinished(path, ok, message, srtPath);
    processNext(); // 队列继续下一个
}
