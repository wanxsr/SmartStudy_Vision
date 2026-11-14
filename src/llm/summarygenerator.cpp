#include "summarygenerator.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QElapsedTimer>
#include <QTimer>
#include <QNetworkReply>
#include <algorithm>
#include <memory>

namespace {

constexpr int kShortCharLimit = 9000;   // 转录全文字符数低于此 → 单次调用出详细笔记。
                                        // 2026-10-16 从 18000 降档：18000 字转录压一份
                                        // ~4K token 输出，转录越长笔记越稀（质量瓶颈）；
                                        // 9000 字以上走分块组装（多 2~3 次请求，十几秒），
                                        // 换每块更密的笔记
constexpr int kMapCuesPerChunk = 160;    // 长转录每块字幕条数（128K 上下文，块大→请求少）
constexpr int kMapOverlapCues = 3;      // 块间重叠，避免在长句中间劈开
constexpr int kSingleMaxTokens = 3800;  // 单次/终稿输出预算（约 4K 上限留安全余量）
constexpr int kMapMaxTokens = 2048;     // 每块详细笔记输出预算（160 条字幕≈700 字笔记，够用）
constexpr int kOutlineMaxTokens = 1500; // 全片导读（主题+大纲+重点+建议）输出预算
// map 阶段并发请求数改档位联动（LlmUtils::cloudMaxInFlight，免费 2 / 收费 6）——
// 免费红线 2026-10-19 实测 1~2、3 路必 429，写死已不可靠（2026-11-14 去常量）
// 流式增量上报节流。字幕叠加层用的是 400ms（自动出字），但这里是给人读的正文，密一点更顺
constexpr int kPartialIntervalMs = 150;

// 图文总结单请求的帧数上限：glm-4v-flash 单请求最多 5 图（超限服务端 HTTP 400
// "输入图片数量超过限制"——上游抓帧上限是 8 张，断点多时必超）。多于 5 帧按时间
// 均匀取样（保首尾），画面是辅助语境，5 帧足够覆盖全片关键位置。
constexpr int kMaxVisionFrames = 5;

QString hms(qint64 sec)
{
    return LlmUtils::formatDuration(sec); // 格式实现收敛在公共层（与断点提示词共用）
}

QString chunkTranscript(const QVector<Subtitle::Cue> &cues)
{
    QString t;
    for (const Subtitle::Cue &c : cues)
        t += QStringLiteral("[%1] %2\n").arg(hms(c.start / 1000), c.text);
    return t;
}

// 结构约定（各提示词共用）：输出为 Markdown（Obsidian 风味）——知识文档单源方言：
// ##/### 小节标题、对比内容用管道表格、公式普通字符。2026-10-08 起【】/◆ 旧风格弃用。
// 「详细笔记」= 保留老师讲的例子/数据/推导/概念解释，而不是压缩成干瘴短句——
// 这是"总结太浅"问题的正面回答：细节是这个产品的价值，不是噪音。
QString buildSinglePrompt(const QString &transcript)
{
    return QStringLiteral(
        "你是课堂视频笔记整理助手。下面是视频字幕转录(每行带时间)。"
        "请整理成一份结构详细、可直接当复习笔记用的中文学习笔记，"
        "用 Markdown 输出（不要解释、不要整体代码块包裹）：\n"
        "## 本节主题\n一句话概述本视频主题\n"
        "## 分节笔记\n按内容顺序分节，每节用「### [大致时间段] 小节标题」起头（参考字幕时间）；\n"
        "  节内用列表写清本节讲了什么（3~8 条要点，保留老师举的例子、数据和关键细节），\n"
        "  并对出现的概念/术语给一句话解释；公式与例题要完整给出推导或解题步骤；\n"
        "  **对比、分类、参数类内容优先用 Markdown 管道表格呈现**（| 列 | 列 | 形式）；\n"
        "  公式用普通字符书写（如 f(x)=ax²+bx+c），不要用 LaTeX 语法\n"
        "## 重点与易错点\n老师强调的重点、易混淆处（结合具体例子说明）\n"
        "## 复习建议\n给学习者的 2~3 条建议\n"
        "要求：忠实于字幕内容，不编造、不遗漏实质内容；例子是笔记的核心价值，不要省略。\n\n"
        "转录：\n%1").arg(transcript);
}

QString buildMapPrompt(const QString &chunkTranscript)
{
    return QStringLiteral(
        "你是课堂视频笔记整理助手。下面是视频字幕的一段(带时间)。"
        "请整理这一段的详细笔记，用 Markdown 输出"
        "（不要解释、不要客套、不要复述整句字幕、不要整体代码块包裹）：\n"
        "- 每小节用「### [12:34-13:00] 小节标题」起头（参考字幕时间）；\n"
        "- 每小节用列表写清讲了什么（保留老师举的例子、数据、推导过程等细节，不要压缩成干瘪短句），"
        "出现的概念/术语给一句话解释；公式与例题完整给出推导或解题步骤；"
        "公式用普通字符，不要用 LaTeX；\n"
        "- 对比、分类、参数类内容用 Markdown 管道表格（| 列 | 列 |）呈现；\n"
        "- 老师强调的重点单独列在最后（「**重点：**…」）。\n\n"
        "字幕：\n%1").arg(chunkTranscript);
}

// 长视频收尾：各块详细笔记已就绪，只让模型产"全片导读"（主题+大纲+重点+建议），
// 详细笔记正文本地拼接——避免把全部细节再喂给一次输出（会被 4K 输出上限截断）。
QString buildOutlinePrompt(const QStringList &chunkNotes)
{
    QString body;
    for (int i = 0; i < chunkNotes.size(); ++i)
        body += QStringLiteral("=== 第%1段笔记 ===\n%2\n").arg(i + 1).arg(chunkNotes.at(i));
    return QStringLiteral(
        "你是课堂视频笔记整理助手。下面是一节课各时间段的详细笔记（由字幕分块整理，"
        "段间可能有少量重复）。请输出全片导读，用 Markdown 输出（不要解释、不要整体代码块包裹）：\n"
        "## 本节主题\n一句话概述全片主题\n"
        "## 全片大纲\n3~8 行，每行「- [起止时间] 小节标题」（综合各段笔记的时间划分）\n"
        "## 重点与易错点\n3~6 条（合并各段重复，保留具体例子）\n"
        "## 复习建议\n2~3 条\n\n"
        "各段详细笔记：\n%1").arg(body);
}

// 图文总结提示词：断点画面清单 + 字幕文本（全文 ≤6000 字直接用；
// 超长则只取每张画面 ±90 秒的附近字幕，避免超出视觉模型上下文）
QString buildVisionPrompt(const QVector<Subtitle::Cue> &cues,
                          const QVector<QPair<qint64, QString>> &frames)
{
    qint64 total = 0;
    for (const Subtitle::Cue &c : cues)
        total += c.text.size();

    QString transcript;
    if (total <= 6000) {
        transcript = chunkTranscript(cues);
    } else {
        QVector<Subtitle::Cue> picked;
        for (const auto &f : frames)
            for (const Subtitle::Cue &c : cues)
                if (c.start >= f.first - 90000 && c.start <= f.first + 90000)
                    picked << c;
        std::sort(picked.begin(), picked.end(),
                  [](const Subtitle::Cue &a, const Subtitle::Cue &b) { return a.start < b.start; });
        picked.erase(std::unique(picked.begin(), picked.end(),
                                 [](const Subtitle::Cue &a, const Subtitle::Cue &b) {
                                     return a.start == b.start;
                                 }),
                     picked.end());
        transcript = chunkTranscript(picked);
        if (transcript.size() > 6000)
            transcript = transcript.left(6000);
    }

    QString frameLines;
    for (int i = 0; i < frames.size(); ++i)
        frameLines += QStringLiteral("画面%1 [%2]\n")
                          .arg(i + 1)
                          .arg(hms(frames.at(i).first / 1000));

    return QStringLiteral(
        "你是课堂视频学习笔记助手。下面提供：①本视频的字幕文本；②按用户标记的重点断点"
        "截取的画面（按出现顺序编号，每张代表一个重点片段开始附近的画面）。\n"
        "请综合画面与字幕，输出结构化中文学习笔记，用 Markdown 输出"
        "（不要解释、不要整体代码块包裹）：\n"
        "## 本节主题\n一句话概述本视频主题\n"
        "## 要点\n按时间顺序列出要点（列表形式）；若某要点与画面 N 的内容相关，"
        "在句末标注 [画面N]；对比类内容用 Markdown 管道表格呈现\n"
        "## 画面说明\n对每张画面写一句「这个时刻为什么重要」\n"
        "## 复习建议\n给学习者的 2~3 条建议\n\n"
        "断点画面清单：\n%1\n\n字幕文本（[时:分:秒] 内容）：\n%2").arg(frameLines, transcript);
}

// 用户填的可能是 base（…/v1 / …/v4）或完整端点，统一补全为 chat/completions（见 LlmUtils）
bool onlineConfigured()
{
    return !AppSettings::llmApiKey().isEmpty();
}

} // namespace

SummaryGenerator::SummaryGenerator(QObject *parent)
    : QObject(parent)
{
    if (onlineConfigured())
        Logger::instance().info(QStringLiteral("内容总结：云端免费 API 模式（%1 @ %2）")
                                    .arg(LlmUtils::onlineChatModel(),
                                         LlmUtils::onlineChatEndpoint()));
    else
        Logger::instance().info(QStringLiteral(
            "内容总结：默认云端免费 API，但未配置 Key——生成总结时将提示配置"
            "（open.bigmodel.cn 注册即得免费 GLM-4-Flash-250414）"));
}

SummaryGenerator::~SummaryGenerator()
{
    stop();
}

bool SummaryGenerator::available() const
{
    return onlineConfigured(); // 内容总结仅走云端：已配 Key 即就绪
}

void SummaryGenerator::stop()
{
    m_generation.invalidate(); // 工作线程循环每 200ms 检查代次，发现变化会自行 kill 进程并退出
    if (m_queueCancel)
        m_queueCancel->store(true); // 撤回还在云端闸里排队的请求（不真实发出）
    m_mapQueue.clear();
    m_mapResults.clear();
    m_mapIndex = 0;
    m_mapPending = 0;
    m_mapDone = nullptr;
    m_busy = false;
    if (!m_replies.isEmpty()) {
        const auto replies = m_replies;
        m_replies.clear();
        for (QNetworkReply *r : replies)
            LlmUtils::cancelReply(r); // 中止全部在途请求；各 finished 回调会 deleteLater 释放
    }
}

void SummaryGenerator::generateAsync(const QString &videoPath,
                                     const QVector<Subtitle::Cue> &cues,
                                     const QVector<QPair<qint64, QString>> &frames)
{
    if (cues.isEmpty() || videoPath.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有总结在生成中"));
        return;
    }
    // 新一轮生成换新取消句柄：stop() 置位只撤回本轮还在闸里排队的请求
    m_queueCancel = std::make_shared<std::atomic<bool>>(false);
    // 内容总结仅走云端免费 API：未配 Key 直接报错引导配置（不再有本地模型兜底）。
    if (!onlineConfigured()) {
        emit failed(videoPath, QStringLiteral(
                                   "未配置在线 API Key：请在「设置 → 在线 API」粘贴 Key"
                                   "（默认免费大模型 GLM-4-Flash-250414，open.bigmodel.cn 注册即得）"));
        return;
    }
    m_busy = true;
    const int gen = m_generation.next();
    m_replies.clear();

    // 图文总结模式（在线视觉模型）：断点画面 + 字幕一次请求。
    if (!frames.isEmpty()) {
        // 视觉模型单请求最多 5 图：多于 5 帧按时间均匀取样（含首尾帧，覆盖全片）
        QVector<QPair<qint64, QString>> visionFrames = frames;
        if (visionFrames.size() > kMaxVisionFrames) {
            QVector<QPair<qint64, QString>> sampled;
            sampled.reserve(kMaxVisionFrames);
            for (int i = 0; i < kMaxVisionFrames; ++i)
                sampled << visionFrames.at(i * (visionFrames.size() - 1) / (kMaxVisionFrames - 1));
            visionFrames = sampled;
        }
        m_pendingFrames = visionFrames;
        emit stateChanged(QStringLiteral("结合断点画面生成总结…"));
        runPrompt(gen, videoPath, buildVisionPrompt(cues, visionFrames), kVisionMaxTokens,
                  true, // 图文总结是终端产物，边收边显示
                  [this, gen, videoPath](const QString &out) {
                      finish(gen, videoPath, {out});
                  },
                  [this, gen, videoPath](const QString &reason) {
                      finishFail(gen, videoPath, reason);
                  });
        return;
    }
    m_pendingFrames.clear();

    qint64 total = 0;
    for (const Subtitle::Cue &c : cues)
        total += c.text.size();

    // 短转录：一次调用直接出详细笔记
    if (total <= kShortCharLimit) {
        emit stateChanged(QStringLiteral("生成总结…"));
        runPrompt(gen, videoPath, buildSinglePrompt(chunkTranscript(cues)), kSingleMaxTokens,
                  true, // 短转录一次出稿，边收边显示
                  [this, gen, videoPath](const QString &out) {
                      finish(gen, videoPath, {out});
                  },
                  [this, gen, videoPath](const QString &reason) {
                      finishFail(gen, videoPath, reason);
                  });
        return;
    }

    // 长转录：分块详细笔记 → 全片导读一次调用 → 本地拼接成稿
    const int cuesPerChunk = kMapCuesPerChunk;
    QStringList prompts;
    int i = 0;
    while (i < cues.size()) {
        const int skip = qMin(cuesPerChunk, cues.size() - i);
        const int end = (i + skip < cues.size())
                            ? qMin(i + skip + kMapOverlapCues, cues.size())
                            : i + skip;
        prompts << buildMapPrompt(chunkTranscript(cues.mid(i, end - i)));
        i += skip;
    }
    emit stateChanged(QStringLiteral("汇总字幕详细笔记(%1 段)…").arg(prompts.size()));
    runBatch(gen, videoPath, prompts,
             [this, gen, videoPath](const QStringList &notes) {
                 runOutline(gen, videoPath, notes);
             });
}

// 通用：并发（在线）或串行（本地）跑一批提示词，结果按下标归位保持时间顺序；
// 全部结束后回调 done(bullets)，失败块的留空，由后续逻辑决定是否整体失败。
void SummaryGenerator::runBatch(int gen, const QString &path, const QStringList &prompts,
                                const std::function<void(const QStringList &)> &done)
{
    if (gen != m_generation.current())
        return;
    m_mapQueue = prompts;
    m_mapResults = QVector<QString>(prompts.size());
    m_mapIndex = 0;
    m_mapPending = 0;
    m_mapRetried.clear();
    m_mapDone = done;
    const int n = LlmUtils::cloudMaxInFlight(); // 档位联动上限（免费 2 / 收费 6），云端闸兜底
    for (int i = 0; i < n; ++i)
        launchBatch(gen, path);
}

void SummaryGenerator::launchBatch(int gen, const QString &path)
{
    if (gen != m_generation.current())
        return;
    // 队列发完且无在途请求 → 收尾
    if (m_mapIndex >= m_mapQueue.size()) {
        if (m_mapPending == 0 && m_mapDone) {
            QStringList bullets;
            for (const QString &r : m_mapResults)
                if (!r.trimmed().isEmpty())
                    bullets << r.trimmed();
            const auto done = m_mapDone;
            m_mapDone = nullptr;
            done(bullets);
        }
        return;
    }
    const int idx = m_mapIndex++;
    sendBatchChunk(gen, path, idx, true);
}

// 发送指定块。countPending=false 用于 429 重发——重试等待期占位从未释放，
// 再 ++ 会让 pending 双计导致收尾判定永不满足。
void SummaryGenerator::sendBatchChunk(int gen, const QString &path, int idx, bool countPending)
{
    if (gen != m_generation.current())
        return;
    if (countPending)
        ++m_mapPending;
    const QString prompt = m_mapQueue.at(idx);
    const auto onResult = [this, gen, path, idx](const QString &out) {
        if (gen != m_generation.current())
            return;
        --m_mapPending;
        if (!out.trimmed().isEmpty())
            m_mapResults[idx] = out.trimmed();
        launchBatch(gen, path); // 补发下一块 / 收尾
    };
    runPrompt(gen, path, prompt, kMapMaxTokens,
              false, // map 分块是中间产物，无人看，不必上报增量
              [onResult](const QString &out) { onResult(out); },
              [this, gen, path, idx, onResult](const QString &reason) {
                  if (gen == m_generation.current()
                      && tryRetryMapChunk(gen, path, idx, reason))
                      return; // 已安排 15 秒后重发，不算失败
                  onResult(QString());
              });
}

// 限流（429）退避：免费 Key 并发红线实测 1~2（2026-10-19），map 并发 2 仍可能撞线，
// 稍等重发即可成功——分块直接留空会让汇总缺一大段。阶梯退避（15s/30s）每块至多
// 重试 2 次，防限流期死循环。
bool SummaryGenerator::tryRetryMapChunk(int gen, const QString &path, int idx,
                                        const QString &reason)
{
    if (!reason.contains(QLatin1String("429")))
        return false;
    const int tried = m_mapRetried.value(idx, 0);
    if (tried >= 2)
        return false;
    m_mapRetried[idx] = tried + 1;
    const int delaySec = (tried == 0) ? 15 : 30;
    emit stateChanged(QStringLiteral("在线 API 触发限流（429），%1 秒后自动重试…")
                          .arg(delaySec));
    QTimer::singleShot(delaySec * 1000, this, [this, gen, path, idx]() {
        if (gen != m_generation.current())
            return;
        sendBatchChunk(gen, path, idx, false); // 占位保持，只重发请求
    });
    return true;
}

// 长视频收尾：各块详细笔记已就绪 → 一次云端调用产全片导读 → 本地拼接成稿。
// 导读失败不整体失败：详细笔记本身已是完整可用的成果，降级交付并记日志
// （重试会重跑全部分块调用，代价远大于价值）。
void SummaryGenerator::runOutline(int gen, const QString &path, const QStringList &chunkNotes)
{
    if (gen != m_generation.current())
        return;
    if (chunkNotes.isEmpty()) {
        finishFail(gen, path, QStringLiteral("未提取到笔记"));
        return;
    }
    emit stateChanged(QStringLiteral("汇总全片大纲…"));
    runPrompt(gen, path, buildOutlinePrompt(chunkNotes), kOutlineMaxTokens,
              false,
              [this, gen, path, chunkNotes](const QString &out) {
                  // 本地拼接：导读 + 分隔线 + 各段详细笔记（时间顺序 = 分块顺序）
                  QString finalText = out.trimmed();
                  if (!finalText.isEmpty())
                      finalText += QStringLiteral("\n\n———— 详细笔记 ————\n\n");
                  finalText += chunkNotes.join(QStringLiteral("\n\n"));
                  finish(gen, path, {finalText});
              },
              [this, gen, path, chunkNotes](const QString &reason) {
                  Logger::instance().warn(
                      QStringLiteral("总结导读调用失败（降级交付详细笔记）：%1").arg(reason));
                  QString finalText = QStringLiteral("（全片导读生成失败，仅呈现详细笔记）\n\n");
                  finalText += chunkNotes.join(QStringLiteral("\n\n"));
                  finish(gen, path, {finalText});
              });
}

void SummaryGenerator::finish(int gen, const QString &path, const QStringList &items)
{
    if (gen != m_generation.current())
        return;
    m_busy = false;
    const QString text = items.isEmpty() ? QString() : items.first().trimmed();
    if (text.isEmpty()) {
        emit failed(path, QStringLiteral("模型输出为空"));
        return;
    }
    emit finished(path, text);
}

void SummaryGenerator::finishFail(int gen, const QString &path, const QString &reason)
{
    if (gen != m_generation.current())
        return;
    m_busy = false;
    emit failed(path, reason);
}

void SummaryGenerator::runPrompt(int gen, const QString &path, const QString &prompt,
                                 int maxNewTokens, bool showProgress,
                                 const std::function<void(const QString &out)> &ok,
                                 const std::function<void(const QString &reason)> &fail)
{
    // 内容总结仅走云端：失败直接报错并给排查指引。
    // map/合并阶段单块失败会跳过继续（runBatch 里失败块留空），全部失败才整体失败。
    runOnlinePrompt(gen, path, prompt, maxNewTokens, showProgress, ok,
                    [this, gen, fail](const QString &reason) {
                        if (gen != m_generation.current())
                            return;
                        fail(QStringLiteral("%1（请检查网络与 API Key）").arg(reason));
                    });
}

// 一次在线调用：请求构造与响应/错误解析在 LlmUtils::postChat（供各云端功能共用），
// 本层只负责代次守卫（stop() 后迟到的结果一律丢弃）、流式增量的节流上报、
// 以及在途请求登记（供 stop 全部中止）。
void SummaryGenerator::runOnlinePrompt(int gen, const QString &path, const QString &prompt,
                                       int maxNewTokens, bool showProgress,
                                       const std::function<void(const QString &out)> &ok,
                                       const std::function<void(const QString &reason)> &fail)
{
    auto okGuard = [this, gen, ok](const QString &out) {
        if (gen == m_generation.current())
            ok(out);
    };
    auto failGuard = [this, gen, fail](const QString &reason) {
        if (gen == m_generation.current())
            fail(reason);
    };

    // 节流：增量可能每几十毫秒来一次，每次都重排面板会闪。末次增量不补发——
    // finish() 会照常发 finished(全文)，面板以完整渲染收尾。
    std::function<void(const QString &)> onDelta;
    if (showProgress) {
        auto clock = std::make_shared<QElapsedTimer>();
        clock->start();
        onDelta = [this, gen, path, clock](const QString &soFar) {
            if (gen != m_generation.current())
                return; // 已被 stop() 作废
            if (clock->elapsed() < kPartialIntervalMs)
                return;
            clock->restart();
            emit partial(path, soFar);
        };
    }

    LlmUtils::ChatParams params;
    params.maxNewTokens = maxNewTokens;
    params.temperature = 0.3;
    params.queueIfBusy = true; // 云端并发闸：map 批量与提炼并跑时排队而非连环 429
    params.cancelFlag = m_queueCancel; // stop() 可撤回还在闸里排队的请求

    QNetworkReply *reply = nullptr;
    if (m_pendingFrames.isEmpty()) {
        reply = LlmUtils::postChat(prompt, params, okGuard, failGuard, onDelta);
    } else {
        // 有断点画面 → 切视觉模型（设置可配，默认 glm-4v-flash，免费）
        params.model = AppSettings::llmApiVisionModel().isEmpty()
                           ? QStringLiteral("glm-4v-flash")
                           : AppSettings::llmApiVisionModel();
        QStringList framePaths;
        framePaths.reserve(m_pendingFrames.size());
        for (const auto &f : m_pendingFrames)
            framePaths << f.second;
        reply = LlmUtils::postVisionChat(prompt, framePaths, params, okGuard, failGuard, onDelta);
    }

    if (reply) { // 并发闸排队时返回空：结果照常经回调送达，此处只登记在途可取消的
        m_replies.insert(reply);
        // reply 由 LlmUtils 在 finished 后 deleteLater；销毁时从在途集合摘除
        connect(reply, &QObject::destroyed, this, [this, reply]() { m_replies.remove(reply); });
    }
}
