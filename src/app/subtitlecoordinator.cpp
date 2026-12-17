#include "subtitlecoordinator.h"

#include "asrhelpers.h"
#include "asrengine.h"
#include "logger.h"
#include "livesubtitlecontroller.h"
#include "mediautils.h"
#include "settingsdialog.h"
#include "subtitletranslator.h" // 自动翻译开关的可用性判定（2026-11-13 双语移植）
#include "subtitlecache.h"
#include "subtitlestore.h"
#include "taskmanager.h"
#include "textpolisher.h"

#include <QFileInfo>
#include <QtConcurrent>

// 引擎/来源 id → 界面显示名（用于字幕“模型一致”提示）
namespace {
QString subtitleModelLabel(const QString &model)
{
    if (model == QStringLiteral("sensevoice"))
        return QStringLiteral("SenseVoice");
    if (model == QStringLiteral("mock"))
        return QStringLiteral("模拟引擎");
    return model.isEmpty() ? QStringLiteral("未知") : model;
}
} // namespace

SubtitleCoordinator::SubtitleCoordinator(Context ctx, TaskManager *taskMgr,
                                         LiveSubtitleController *liveSub, QObject *parent)
    : QObject(parent)
    , m_ctx(std::move(ctx))
    , m_taskMgr(taskMgr)
    , m_liveSub(liveSub)
    , m_polisher(new TextPolisher(this))
{
    m_partialPersistClock.start(); // 部分进度落盘节流起点

    // 实时识别完整 → 只做“识别完毕”的状态固化；AI 校对改为用户手动触发
    //（工具 → AI 优化字幕 / 课程右键），识别完成后不再自动跑本地大模型
    connect(m_liveSub, &LiveSubtitleController::recognitionComplete, this,
            &SubtitleCoordinator::onRecognitionComplete);
    connect(m_liveSub, &LiveSubtitleController::recognitionFailed, this,
            &SubtitleCoordinator::onRecognitionFailed);
    // 在线校对失败 → 提示本轮余下块保留原文（不等于功能失败，冷却期满自动重试在线）
    connect(m_polisher, &TextPolisher::onlineDown, this, [this](const QString &path) {
        emit notifyUser(
            QStringLiteral("在线 AI 校对失败，本轮余下块保留原文（%1）")
                .arg(QFileInfo(path).fileName()),
            6000);
    });
    // 校对修订后即时固化（重启后调用的就是优化稿）
    connect(m_polisher, &TextPolisher::polished, this, &SubtitleCoordinator::onPolished);
    // 按块推进：全部块结束 = 识别+优化都完毕 → 标记“已保存”并固化
    connect(m_polisher, &TextPolisher::chunkFinished, this, &SubtitleCoordinator::onChunkFinished);
    // 任务队列右键取消 live「优化字幕」监视行 → 停校对并清块计数（此后可重新起跑）
    if (m_taskMgr)
        connect(m_taskMgr, &TaskManager::livePolishCancelRequested, this,
                &SubtitleCoordinator::cancelPolishFor);
}

// 模拟引擎运行警示：mock 是演示用假引擎（毫秒级固定演示句，非真实转写）。
// 字幕“一直是演示内容/默认句”的最常见原因就是引擎被切在模拟档——开识别前明确告知。
void SubtitleCoordinator::warnIfMockEngine()
{
    if (resolveAsrEngineId() != QStringLiteral("mock"))
        return;
    Logger::instance().warn(QStringLiteral(
        "当前为模拟引擎：将生成演示字幕而非真实识别结果（设置→引擎 可切回 SenseVoice/自动）"));
    emit notifyUser(QStringLiteral("当前是模拟引擎，字幕为演示内容；请在 设置→引擎 切回 SenseVoice/自动"),
                    8000);
}

// ---- 缓存装载 ----

// 内存没有字幕时从磁盘缓存装载（视频文件未变才采纳），两级状态一并恢复。
// 识别/校对/编辑是内存优先，这里作为“重启后再次播放直接调用”的补给线。
void SubtitleCoordinator::ensureCachedSubtitles(const QString &path)
{
    if (path.isEmpty() || SubtitleStore::instance().hasCues(path))
        return;
    QVector<Subtitle::Cue> cues;
    QString model;
    bool complete = false, recognized = false, polished = false;
    if (!SubtitleCache::tryLoad(path, &cues, &model, &complete, &recognized, &polished)
        || cues.isEmpty())
        return;
    // 模拟引擎的演示句不是真实字幕：引擎已切真时，mock 成稿视为污染稿——
    // 清除缓存记录并按无字幕处理（走正常流程用当前引擎重新识别）。
    // 现存被 mock 固化的成稿由此自愈（2026-10-19 事故：演示句被固化成“已保存成稿”，
    // AI 校对在其上“修正 0 行”进一步固化，字幕面板一直显示默认演示句）
    if (model == QStringLiteral("mock") && resolveAsrEngineId() != QStringLiteral("mock")) {
        SubtitleCache::remove(path);
        Logger::instance().info(QStringLiteral(
            "已清除模拟引擎生成的演示字幕（引擎已切真，将重新识别）：%1")
                                    .arg(QFileInfo(path).fileName()));
        return;
    }
    SubtitleStore::instance().setSubtitleModel(path, model);
    SubtitleStore::instance().setRecognized(path, recognized);
    SubtitleStore::instance().setComplete(path, complete);
    SubtitleStore::instance().setPolished(path, polished);
    SubtitleStore::instance().setCues(path, cues);
    Logger::instance().info(QStringLiteral("已从缓存装载字幕：%1（%2 条，%3，模型 %4）")
                                .arg(QFileInfo(path).fileName())
                                .arg(cues.size())
                                .arg(complete ? (polished ? QStringLiteral("已保存成稿")
                                                          : QStringLiteral(
                                                                "已保存成稿（未经 AI 校对，将补跑）"))
                                              : recognized ? QStringLiteral("已识别未优化，将补跑优化")
                                                           : QStringLiteral("部分进度，将续接识别"))
                                .arg(model.isEmpty() ? QStringLiteral("未知") : model));
}

// ---- 固化 ----

// 把当前内存字幕 + 模型 + 两级状态固化到磁盘（识别/校对/编辑等“定型”时刻调用）。
// 仅课程列表内的视频才写：已移除的视频不允许被迟到的完成事件“复活”出缓存。
void SubtitleCoordinator::persistSubtitles(const QString &path)
{
    if (path.isEmpty() || !m_ctx.courseContains || !m_ctx.courseContains(path))
        return;
    if (!SubtitleStore::instance().hasCues(path))
        return;
    // 模拟引擎的演示句不落库：mock 是演示用假引擎，它的输出一旦被固化成“已保存
    // 成稿”，之后每次打开都会装载这些假字幕，把真字幕挡在外面（演示稿留在内存即可）
    if (SubtitleStore::instance().subtitleModel(path) == QStringLiteral("mock"))
        return;
    if (!SubtitleCache::write(path, SubtitleStore::instance().cues(path),
                              SubtitleStore::instance().subtitleModel(path),
                              SubtitleStore::instance().isComplete(path),
                              SubtitleStore::instance().isRecognized(path),
                              SubtitleStore::instance().isPolished(path)))
        Logger::instance().warn(QStringLiteral("字幕成稿写入失败（DB 不可用/磁盘已满？）：%1")
                                    .arg(QFileInfo(path).fileName()));
}

void SubtitleCoordinator::onCuesUpdated(const QString &path)
{
    // 部分进度周期落盘（20s 一次）：中途关程序，下次打开从断点续识别而不是从头来
    if (m_liveSub && m_liveSub->isActiveFor(path) && m_partialPersistClock.elapsed() > 20000) {
        m_partialPersistClock.restart();
        persistSubtitles(path);
    }
}

void SubtitleCoordinator::persistActiveProgress(const QString &path)
{
    if (m_liveSub && m_liveSub->isActiveFor(path))
        persistSubtitles(path);
}

// ---- 校对（AI 优化字幕，仅手动触发） ----

// 手动入口的可用条件：已配置在线 API Key（本地通道已移除）。
// 不再读取“自动校对”设置——识别完成后不会自动跑，用户点「AI 优化字幕」即可重跑。
bool SubtitleCoordinator::polishUsable() const
{
    return m_polisher && m_polisher->available();
}

void SubtitleCoordinator::polishSubtitles(const QString &path)
{
    if (path.isEmpty() || !polishUsable())
        return;
    if (!SubtitleStore::instance().hasCues(path))
        return;
    if (!m_ctx.courseContains || !m_ctx.courseContains(path))
        return; // 已移除的课程：不再为其排队校对（防迟到完成事件复活已删数据）
    if (m_polishPendingCount.value(path, 0) > 0)
        return; // 该视频已有校对块在跑/排队，避免重复提交
    // 全片分块后台校对：一块一次在线调用，双块并行，失败那块保留原文
    const QVector<Subtitle::Cue> all = SubtitleStore::instance().cues(path);
    constexpr int kChunk = 30;
    int chunks = 0;
    int done = 0;
    for (int i = 0; i < all.size(); i += kChunk) {
        const QVector<Subtitle::Cue> chunk = all.mid(i, kChunk);
        m_polisher->polishAsync(path, chunk);
        done += chunk.size();
        ++chunks;
    }
    m_polishPendingCount[path] = chunks; // 全部块结束（chunkFinished 计数归零）→ 标记已保存
    m_polishChunkTotal[path] = chunks;   // 监视行进度显示用（n/总块数）
    // 任务队列挂「优化字幕」监视行：当前片的实时校对过程可视化（与实时字幕行同一机制，
    // 不参与播放互斥/不占队列调度）；块进度与完成经 onChunkFinished 驱动
    if (m_taskMgr)
        m_taskMgr->addLiveTask(path, QStringLiteral("AI 优化字幕（0/%1 块）").arg(chunks),
                               TaskOp::Polish);
    Logger::instance().info(QStringLiteral("AI 校对：已提交整片 %1 行字幕分块(%2)")
                                .arg(done)
                                .arg(QFileInfo(path).fileName()));
}

void SubtitleCoordinator::onPolished(const QString &path)
{
    Logger::instance().info(QStringLiteral("AI 校对完成：%1")
                                .arg(QFileInfo(path).fileName()));
    emit subtitlesChanged(path); // 先让画面/编辑器用新文本重绘
    persistSubtitles(path);      // 校对修订后的字幕即时固化（重启后调用的是优化版）
}

void SubtitleCoordinator::onChunkFinished(const QString &path, int changed)
{
    m_polishChangedSum[path] += changed; // 修正总量（完成文案如实汇报用）
    const int remaining = m_polishPendingCount.value(path, 0) - 1;
    if (remaining > 0) {
        m_polishPendingCount[path] = remaining;
        // 监视行推进：AI 优化字幕（已完成块/总块数）；行已被用户移除则静默跳过
        if (m_taskMgr) {
            const int lid = m_taskMgr->liveTaskId(path, TaskOp::Polish);
            if (lid >= 0) {
                const int total = qMax(remaining, m_polishChunkTotal.value(path, 0));
                m_taskMgr->updateTask(lid, TaskState::Running,
                                      QStringLiteral("AI 优化字幕（%1/%2 块）")
                                          .arg(total - remaining)
                                          .arg(total));
            }
        }
        return;
    }
    m_polishPendingCount.remove(path);
    m_polishChunkTotal.remove(path);
    // 全部块结束：监视行置完成（「清空已完成」可清）；下轮再校对会复用该行重新起跑
    if (m_taskMgr) {
        const int lid = m_taskMgr->liveTaskId(path, TaskOp::Polish);
        if (lid >= 0) {
            const int sum = m_polishChangedSum.value(path);
            m_taskMgr->updateTask(lid, TaskState::Ok,
                                  sum > 0 ? QStringLiteral("优化完成（修正 %1 条）").arg(sum)
                                          : QStringLiteral("已校对，未发现需要修正的内容"));
        }
    }
    m_polishChangedSum.remove(path);
    if (!SubtitleStore::instance().hasCues(path))
        return;
    // 本轮校对已完整跑过（即使一块都没改，也标记已校对，避免每次打开都重跑）
    SubtitleStore::instance().setPolished(path, true);
    if (!SubtitleStore::instance().isComplete(path)) {
        SubtitleStore::instance().setComplete(path, true); // 已保存 = 识别+优化都完毕
        Logger::instance().info(QStringLiteral("字幕已保存（识别+优化完毕）：%1")
                                    .arg(QFileInfo(path).fileName()));
    } else {
        Logger::instance().info(QStringLiteral("AI 优化完成，字幕已更新：%1")
                                    .arg(QFileInfo(path).fileName()));
    }
    persistSubtitles(path);
    // 自动翻译（默认关，设置→通用）：文本已校对定型 → 旧译文过时，按设置自动重翻
    if (AppSettings::translateAutoAfterRecognize() && SubtitleTranslator::available() && m_taskMgr)
        m_taskMgr->addTasks({path}, TaskOp::Translate);
}

void SubtitleCoordinator::cancelPolishFor(const QString &path)
{
    if (m_polisher)
        m_polisher->cancelFor(path); // 丢弃该视频排队/在跑的 AI 校对块
    // 作废的块不会发 chunkFinished → 计数残留会让该视频此后的 polishSubtitles
    // 被“已有块在跑”守卫永久挡住（移除课程后重新加入的场景）。一并清掉。
    m_polishPendingCount.remove(path);
    m_polishChunkTotal.remove(path);
    m_polishChangedSum.remove(path);
    // 监视行同步收尾：块被作废后不会再有 chunkFinished 来推进/收尾它，
    // 不置终态会永远停在“处理中”（清空已完成也够不着它）
    if (m_taskMgr) {
        const int lid = m_taskMgr->liveTaskId(path, TaskOp::Polish);
        if (lid >= 0)
            m_taskMgr->updateTask(lid, TaskState::Cancelled, QStringLiteral("已取消"));
    }
}

void SubtitleCoordinator::shutdownPolish() const
{
    // 校对走在线请求、不在 ProcessRegistry 里，须显式停（作废在途请求+清排队块）
    if (m_polisher)
        m_polisher->stop();
}

// ---- 实时识别回调 ----

void SubtitleCoordinator::onLiveStateChanged(const QString &info)
{
    if (info.isEmpty()) {
        // 停止（关闭字幕/切走视频）：该行还停在“处理中”未完成就移除；
        // 已识别完整的保留为完成行，由「清空已完成」清除
        if (m_taskMgr && !m_liveTaskPath.isEmpty()) {
            const int lid = m_taskMgr->liveTaskId(m_liveTaskPath);
            if (lid >= 0 && m_taskMgr->stateOf(lid) == TaskState::Running)
                m_taskMgr->removeTasks({lid});
        }
        m_liveTaskPath.clear();
        return;
    }
    emit notifyUser(info, 4000);
    if (m_taskMgr && !m_liveTaskPath.isEmpty()) {
        const int lid = m_taskMgr->liveTaskId(m_liveTaskPath);
        if (lid >= 0)
            m_taskMgr->updateTask(lid, TaskState::Running,
                                  info + QStringLiteral("（实时识别）"));
    }
}

void SubtitleCoordinator::onRecognitionComplete(const QString &path)
{
    if (m_taskMgr) {
        const int lid = m_taskMgr->liveTaskId(path);
        if (lid >= 0)
            m_taskMgr->updateTask(lid, TaskState::Ok, QStringLiteral("已识别完整"));
    }
    SubtitleStore::instance().setRecognized(path, true); // 识别完毕
    // 识别完成即视为成稿：AI 校对已改为手动入口，不再等优化完成才置“已保存”。
    // polished 保持原值（false=尚未校对），手动优化完成后由 onChunkFinished 翻转。
    SubtitleStore::instance().setComplete(path, true);
    persistSubtitles(path);
    // 自动翻译（默认关，设置→通用）：识别完毕即自动入队「翻译字幕」（双语）
    if (AppSettings::translateAutoAfterRecognize() && SubtitleTranslator::available() && m_taskMgr)
        m_taskMgr->addTasks({path}, TaskOp::Translate);
    if (m_taskMgr)
        m_taskMgr->start(); // 重新调度：被字幕卡住的总结任务此时可运行
    m_failedAsrPaths.remove(path); // 之前失败过的话，这次成功即解除本会话封锁
    // 识别已完整 → 停掉控制器（500ms 播放头轮询 + 400ms 落盘定时器不再空转）。
    // stop() 发的 stateChanged("") 不会移除监视行：该行已置 Ok，按“已完成行保留”
    if (m_liveSub)
        m_liveSub->stop();
}

void SubtitleCoordinator::onRecognitionFailed(const QString &path, const QString &reason)
{
    m_failedAsrPaths.insert(path); // 本会话不再对该片自动重试；手动生成仍允许
    if (!SubtitleStore::instance().hasCues(path)) {
        SubtitleStore::instance().setRecognized(path, false);
        SubtitleStore::instance().setComplete(path, false);
    }
    Logger::instance().warn(QStringLiteral("字幕识别失败：%1：%2")
                                .arg(QFileInfo(path).fileName(), reason));
    if (m_taskMgr) {
        const int lid = m_taskMgr->liveTaskId(path);
        if (lid >= 0)
            m_taskMgr->updateTask(lid, TaskState::Failed,
                                  QStringLiteral("失败：%1").arg(reason));
        m_taskMgr->start(); // 唤醒被"等字幕"卡住的总结/优化任务
    }
    emit notifyUser(QStringLiteral("字幕识别失败：%1").arg(reason), 8000);
}

// ---- 媒体加载决策与生成入口 ----

// 切换视频的字幕总决策：自动识别开着且字幕显示、新视频无字幕/识别未完整 → 实时识别
// （部分进度由控制器按覆盖区间续接）；识别已完成 → 直接叠加，不做任何自动优化。
// 字幕关着则停掉实时识别。“自动识别字幕”关闭时不再自动起识别（手动入口不受影响）。
void SubtitleCoordinator::handleMediaLoaded(const QString &path, qint64 dur, qint64 resumePos)
{
    ensureCachedSubtitles(path);
    const bool hasCues = SubtitleStore::instance().hasCues(path);
    const bool recognized = SubtitleStore::instance().isRecognized(path);
    const bool complete = SubtitleStore::instance().isComplete(path);
    const bool autoRecognize = AppSettings::autoRecognizeSubtitles();
    const bool subEnabled = m_ctx.subtitlesEnabled && m_ctx.subtitlesEnabled();
    if (autoRecognize && subEnabled && !m_failedAsrPaths.contains(path)
        && (!hasCues || !recognized)) {
        startRecognitionForMedia(path, dur, resumePos, hasCues);
        return; // 识别分支已接管（无音频轨/引擎未就绪预检在后台线程，回调后继续）
    }
    if (hasCues && recognized && !complete) {
        // 旧状态（识别完但没跑过优化）统一补成“已保存”：识别完成即算成稿，
        // AI 校对不再自动执行；想重新校对请用「工具 → AI 优化字幕」。
        SubtitleStore::instance().setComplete(path, true);
        persistSubtitles(path);
    } else if (autoRecognize && !hasCues && !subEnabled) {
        // 没字幕又没启动识别：唯一原因是字幕开关没开（自动识别总闸），提示一句
        emit notifyUser(QStringLiteral("播放器字幕开关未开启，不会自动识别字幕"), 5000);
    } else if (autoRecognize && !hasCues && m_failedAsrPaths.contains(path)) {
        Logger::instance().info(
            QStringLiteral("该视频上次识别未得到字幕，本会话不再自动重试（可手动生成）：%1")
                .arg(QFileInfo(path).fileName()));
    }
    if (!subEnabled && m_liveSub)
        m_liveSub->stop();
}

// mediaLoaded 的自动识别分支。无音频轨预检（hasAudioStream 内部同步跑 ffmpeg，最长 10s）
// 移入后台线程执行；回 GUI 后经代次守卫确认期间未换片/未重入，才继续启动实时识别。
void SubtitleCoordinator::startRecognitionForMedia(const QString &path, qint64 dur,
                                                   qint64 resumePos, bool hasCues)
{
    auto beginRecognition = [this, path, dur, hasCues, resumePos]() {
        // 引擎就绪预检（只查文件存在性，GUI 线程可承受）：未就绪明确报因并停在这里，
        // 不进实时循环——否则整片窗口逐个空转，最后被误报成“未识别到任何人声”
        QString engineWhy;
        if (!asrEngineReady(&engineWhy)) {
            Logger::instance().warn(QStringLiteral("自动识别跳过：识别引擎未就绪：%1（%2）")
                                        .arg(engineWhy, QFileInfo(path).fileName()));
            emit notifyUser(
                QStringLiteral("字幕识别引擎未就绪：%1（设置→引擎 可检查模型路径）")
                    .arg(engineWhy),
                8000);
            return;
        }
        warnIfMockEngine();
        // 识别未完整：标记后从续播位置起续接识别（已覆盖区间由控制器自动跳过）
        SubtitleStore::instance().setRecognized(path, false);
        SubtitleStore::instance().setComplete(path, false);
        if (!hasCues) // 全新识别：打模型标记（部分进度沿用缓存里带的标记）
            SubtitleStore::instance().setSubtitleModel(path, resolveAsrEngineId());
        const qint64 anchor = qBound<qint64>(0, resumePos, qMax<qint64>(0, dur - 1000));
        m_liveSub->startFor(path, anchor, dur);
        ensureLiveSubtitleTask();
    };
    const quint64 gen = ++m_audioProbeGen;
    (void)QtConcurrent::run([this, gen, path, beginRecognition]() {
        const bool hasAudio = AsrHelpers::hasAudioStream(path, MediaUtils::findFfmpeg());
        QMetaObject::invokeMethod(
            this,
            [this, gen, path, hasAudio, beginRecognition]() {
                if (gen != m_audioProbeGen)
                    return; // 预检期间已换片/重新触发：迟到结果作废
                if (!hasAudio) {
                    // 无音频轨：切片必失败，不再空转（结果会是零字幕假成功）
                    Logger::instance().warn(
                        QStringLiteral("自动识别跳过：该视频没有音频轨：%1")
                            .arg(QFileInfo(path).fileName()));
                    emit notifyUser(QStringLiteral("该视频没有音频轨，无法识别字幕"), 5000);
                    return;
                }
                beginRecognition();
            },
            Qt::QueuedConnection);
    });
}

void SubtitleCoordinator::startSubtitleGeneration(const QString &path, bool quiet)
{
    if (path.isEmpty()) {
        emit notifyUser(QStringLiteral("请先打开一个视频再生成字幕"), 4000);
        return;
    }
    // 此前识别并优化过的字幕已在磁盘 → 先装载，命中则下方“已有字幕”路径直接跳过重新生成
    ensureCachedSubtitles(path);
    const QString curModel = resolveAsrEngineId();
    // 旧模型标记必须先取后写：缓存装载带来的标记若被当前模型覆盖，
    // “模型不一致→确认重生成”的比对将永远相等而失效
    const bool hasExisting = SubtitleStore::instance().hasCues(path);
    const QString oldModel = hasExisting ? SubtitleStore::instance().subtitleModel(path)
                                         : QString();
    if (!hasExisting)
        SubtitleStore::instance().setSubtitleModel(path, curModel);

    if (hasExisting) {
        const bool recognized = SubtitleStore::instance().isRecognized(path);
        const bool complete = SubtitleStore::instance().isComplete(path);
        const bool polished = SubtitleStore::instance().isPolished(path);
        if (oldModel.isEmpty() || oldModel == curModel) {
            if (!recognized) {
                // 识别未完整：不重新生成，直接续接识别（已识别区间由控制器跳过）
                if (!quiet)
                    emit notifyUser(QStringLiteral("字幕未识别完整，将从断点续接"), 4000);
                queueSubtitleGeneration(path, quiet);
                return;
            }
            if (!complete) {
                // 旧状态（识别完成但没跑过优化）：直接补成“已保存”。AI 校对已改为
                // 手动入口，这里不再自动起本地大模型任务。
                SubtitleStore::instance().setComplete(path, true);
                persistSubtitles(path);
                if (!quiet)
                    emit notifyUser(
                        QStringLiteral("该视频已有字幕；AI 校对未运行，需要时用「工具 → AI 优化字幕」"),
                        5000);
                return;
            }
            if (!quiet)
                emit notifyUser(
                    polished ? QStringLiteral("字幕已保存（识别+校对完毕），无需重新生成")
                             : QStringLiteral("该视频已有字幕（尚未 AI 校对，可用「工具 → AI 优化字幕」）"),
                    5000);
            return;
        }
        // 模型不一致：确认后用新模型覆盖重生成（仅用于不同 ASR 模型之间切换）
        if (!m_ctx.confirmModelSwitch
            || !m_ctx.confirmModelSwitch(oldModel, curModel)) {
            if (!quiet)
                emit notifyUser(QStringLiteral("已取消重新生成"), 3000);
            return;
        }
        Logger::instance().info(QStringLiteral("按新模型重新生成字幕：%1（%2 → %3）")
                                    .arg(QFileInfo(path).fileName(), oldModel, curModel));
        SubtitleStore::instance().removeCues(path); // 清旧字幕，走下方生成流程
        SubtitleStore::instance().setSubtitleModel(path, curModel); // 标记本次生成所用模型
        SubtitleCache::remove(path); // 磁盘缓存一并清掉，避免旧字幕被再次装载
        m_ctx.onModelWipe(path); // 通知宿主清理画面叠加/编辑器展示（见 Context）
    }

    // 一律走语音生成：当前片→实时识别，其他片→任务队列整段（不再检测内嵌字幕轨）
    queueSubtitleGeneration(path, quiet);
}

void SubtitleCoordinator::queueSubtitleGeneration(const QString &path, bool quiet)
{
    // 音频轨预检（hasAudioStream 同步跑 ffmpeg，最长 10s）放后台线程：GUI 线程
    // 直跑会把界面冻住最长 10 秒（startRecognitionForMedia 同款模式；共用
    // m_audioProbeGen 代次——期间换片/重新触发时迟到结果作废，后到者接管）
    const quint64 gen = ++m_audioProbeGen;
    (void)QtConcurrent::run([this, gen, path, quiet]() {
        const bool hasAudio = AsrHelpers::hasAudioStream(path, MediaUtils::findFfmpeg());
        QMetaObject::invokeMethod(
            this,
            [this, gen, path, quiet, hasAudio]() {
                if (gen != m_audioProbeGen)
                    return; // 预检期间已换片/重新触发：迟到结果作废
                if (!hasAudio) {
                    Logger::instance().warn(QStringLiteral("生成字幕：该视频没有音频轨：%1")
                                                .arg(QFileInfo(path).fileName()));
                    if (!quiet)
                        emit notifyUser(QStringLiteral("该视频没有音频轨，无法识别字幕"), 5000);
                    return;
                }
                queueSubtitleGenerationChecked(path, quiet);
            },
            Qt::QueuedConnection);
    });
}

// queueSubtitleGeneration 的后半段（音频轨确认后；GUI 线程）。
void SubtitleCoordinator::queueSubtitleGenerationChecked(const QString &path, bool quiet)
{
    m_failedAsrPaths.remove(path); // 显式发起生成 = 用户要求重试，解除会话级自动重试封锁
    warnIfMockEngine();
    // 当前正在播放的视频：走实时字幕控制器（B 站式边看边出）；
    // 同时在任务队列里挂一行「实时字幕」监视进度（识别完整后自动置为“完成”）
    if (path == m_ctx.currentVideoPath()) {
        if (!m_liveSub->isActiveFor(path)) {
            // 引擎就绪预检（只查文件存在性）：未就绪就明确报因停在这里，
            // 不再进实时循环——否则每个窗口空转两次、最后误报“未识别到任何人声”
            QString engineWhy;
            if (!asrEngineReady(&engineWhy)) {
                Logger::instance().warn(QStringLiteral("实时字幕：识别引擎未就绪：%1")
                                            .arg(engineWhy));
                if (!quiet)
                    emit notifyUser(
                        QStringLiteral("字幕识别引擎未就绪：%1（设置→引擎 可检查模型路径）")
                            .arg(engineWhy),
                        8000);
                return;
            }
            m_liveSub->startFor(path, m_ctx.playheadMs(), m_ctx.mediaDurationMs());
            ensureLiveSubtitleTask();
        }
        return;
    }
    // 非当前视频：已有识别完成的字幕 → 直接视为成稿，不再重新识别、也不自动优化。
    // AI 校对应由用户从课程右键「AI 优化字幕」显式触发。
    if (SubtitleStore::instance().hasCues(path) && SubtitleStore::instance().isRecognized(path)) {
        if (!SubtitleStore::instance().isComplete(path)) {
            SubtitleStore::instance().setComplete(path, true);
            persistSubtitles(path);
        }
        if (!quiet)
            emit notifyUser(
                QStringLiteral("该视频已有字幕，未重复识别；需要校对可用右键「AI 优化字幕」"),
                5000);
        return;
    }
    bool pending = false;
    if (m_taskMgr) {
        for (const TaskItem &t : m_taskMgr->tasks()) {
            if (t.path == path && t.op == TaskOp::Subtitle
                && (t.state == TaskState::Queued || t.state == TaskState::Running)) {
                pending = true;
                break;
            }
        }
    }
    if (pending) {
        if (!quiet)
            emit notifyUser(QStringLiteral("该视频的生成字幕任务已在队列中"), 3000);
        return;
    }
    // 空闲时自动执行；走到这里说明已判定该视频需要（重新）识别——先移除其"已完成"
    // 的历史字幕行（含曾假成功零字幕的监视行），否则 addTasks 的"已完成不重复加入"
    // 会把这次入队挡掉，视频被焊死成永远无法重试
    if (m_taskMgr) {
        m_taskMgr->removeCompletedTasks(path, TaskOp::Subtitle);
        const int added = m_ctx.enqueue({path}, TaskOp::Subtitle, QString(), quiet);
        if (added > 0)
            Logger::instance().info(QStringLiteral("已加入队列生成字幕：%1")
                                        .arg(QFileInfo(path).fileName()));
    }
}

void SubtitleCoordinator::ensureLiveSubtitleTask()
{
    const QString path = m_ctx.currentVideoPath();
    if (path.isEmpty() || !m_taskMgr || !m_liveSub || !m_liveSub->isActiveFor(path))
        return;
    if (m_taskMgr->liveTaskId(path) < 0) {
        // 已有部分字幕 → 是“续接识别”而不是从头识别，任务行文案如实区分
        const bool resuming = SubtitleStore::instance().hasCues(path);
        m_taskMgr->addLiveTask(path, resuming ? QStringLiteral("实时字幕：续接识别")
                                              : QStringLiteral("实时字幕识别中"));
        m_liveTaskPath = path;
    }
}
