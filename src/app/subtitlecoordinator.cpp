#include "subtitlecoordinator.h"

#include "asrhelpers.h"
#include "asrengine.h"
#include "logger.h"
#include "livesubtitlecontroller.h"
#include "mediautils.h"
#include "settingsdialog.h"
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

    // 实时识别完整 → 整片分块校对（用户可边看边改，校对只原位替换文本）
    connect(m_liveSub, &LiveSubtitleController::recognitionComplete, this,
            &SubtitleCoordinator::onRecognitionComplete);
    connect(m_liveSub, &LiveSubtitleController::recognitionComplete, this,
            &SubtitleCoordinator::polishSubtitles);
    connect(m_liveSub, &LiveSubtitleController::recognitionFailed, this,
            &SubtitleCoordinator::onRecognitionFailed);
    // 校对修订后即时固化（重启后调用的就是优化稿）
    connect(m_polisher, &TextPolisher::polished, this, &SubtitleCoordinator::onPolished);
    // 按块推进：全部块结束 = 识别+优化都完毕 → 标记“已保存”并固化
    connect(m_polisher, &TextPolisher::chunkFinished, this, &SubtitleCoordinator::onChunkFinished);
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

// ---- 校对（AI 优化字幕） ----

bool SubtitleCoordinator::polishUsable() const
{
    return AppSettings::autoPolishSubtitles() && m_polisher && m_polisher->available();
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
    // 全片分块后台校对：一块一次 llama-cli 调用，内部队列串行，失败那块保留原文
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
    persistSubtitles(path); // 校对修订后的字幕即时固化（重启后调用的是优化版）
}

void SubtitleCoordinator::onChunkFinished(const QString &path)
{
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
        if (lid >= 0)
            m_taskMgr->updateTask(lid, TaskState::Ok, QStringLiteral("优化完成"));
    }
    if (!SubtitleStore::instance().hasCues(path))
        return;
    // 本轮校对已完整跑过（即使一块都没改，也标记已校对，避免每次打开都重跑）
    SubtitleStore::instance().setPolished(path, true);
    if (!SubtitleStore::instance().isComplete(path)) {
        SubtitleStore::instance().setComplete(path, true); // 已保存 = 识别+优化都完毕
        Logger::instance().info(QStringLiteral("字幕已保存（识别+优化完毕）：%1")
                                    .arg(QFileInfo(path).fileName()));
    } else {
        Logger::instance().info(QStringLiteral("未校对的旧成稿补跑优化完成：%1")
                                    .arg(QFileInfo(path).fileName()));
    }
    persistSubtitles(path);
}

void SubtitleCoordinator::cancelPolishFor(const QString &path)
{
    if (m_polisher)
        m_polisher->cancelFor(path); // 丢弃该视频排队/在跑的 AI 校对块
    // 作废的块不会发 chunkFinished → 计数残留会让该视频此后的 polishSubtitles
    // 被“已有块在跑”守卫永久挡住（移除课程后重新加入的场景）。一并清掉。
    m_polishPendingCount.remove(path);
    m_polishChunkTotal.remove(path);
}

void SubtitleCoordinator::shutdownPolish() const
{
    // 校对进程不在 ProcessRegistry 里，须显式停（杀 llama 进程+清排队块）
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
    if (!polishUsable())
        SubtitleStore::instance().setComplete(path, true); // 无优化可跑：识别完即已保存
    persistSubtitles(path); // 固化（complete 标记待优化完成后由块计数翻转）
    if (m_taskMgr)
        m_taskMgr->start(); // 重新调度：被字幕卡住的总结任务此时可运行
    m_failedAsrPaths.remove(path); // 之前失败过的话，这次成功即解除本会话封锁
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
// （部分进度由控制器按覆盖区间续接）；已识别未优化 → 只补跑优化；已保存 → 什么都不做。
// 字幕关着则停掉实时识别。“自动识别字幕”关闭时不再自动起识别（手动入口不受影响）。
void SubtitleCoordinator::handleMediaLoaded(const QString &path, qint64 dur, qint64 resumePos)
{
    ensureCachedSubtitles(path);
    const bool hasCues = SubtitleStore::instance().hasCues(path);
    const bool recognized = SubtitleStore::instance().isRecognized(path);
    const bool complete = SubtitleStore::instance().isComplete(path);
    const bool polished = SubtitleStore::instance().isPolished(path);
    const bool autoRecognize = AppSettings::autoRecognizeSubtitles();
    const bool subEnabled = m_ctx.subtitlesEnabled && m_ctx.subtitlesEnabled();
    if (autoRecognize && subEnabled && !m_failedAsrPaths.contains(path)
        && (!hasCues || !recognized)) {
        startRecognitionForMedia(path, dur, resumePos, hasCues);
        return; // 识别分支已接管（无音频轨/引擎未就绪预检在后台线程，回调后继续）
    }
    if (hasCues && recognized && !complete) {
        // 已识别未优化（上次优化被取消/中断/尚未跑完）：只补优化，不重复识别
        if (polishUsable()) {
            polishSubtitles(path);
        } else {
            SubtitleStore::instance().setComplete(path, true); // 无优化可跑即视为已保存
            persistSubtitles(path);
        }
    } else if (hasCues && recognized && complete && !polished && polishUsable()) {
        // 旧版“无优化可跑即已保存”固化的未校对成稿：优化器就绪后补跑一轮校对。
        // 不再走识别（文本与时间轴已定），跑完 polished 落库，之后重开零动作
        emit notifyUser(QStringLiteral("该视频字幕尚未 AI 校对，正在补跑优化"), 4000);
        polishSubtitles(path);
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
                // 已识别未优化（未保存）：只补跑优化，不重复识别。
                // 当前片直接走校对器；非当前片入队「优化字幕」任务（统一在队列可见）
                if (polishUsable()) {
                    if (path == m_ctx.currentVideoPath()) {
                        if (!quiet)
                            emit notifyUser(QStringLiteral("字幕已识别未优化，正在补跑优化"),
                                            4000);
                        polishSubtitles(path);
                    } else {
                        queueSubtitleGeneration(path, quiet);
                    }
                } else {
                    SubtitleStore::instance().setComplete(path, true); // 无优化可跑即已保存
                    persistSubtitles(path);
                    if (!quiet)
                        emit notifyUser(QStringLiteral("该视频已有字幕（可直接叠加/编辑）"),
                                        4000);
                }
                return;
            }
            if (!polished && polishUsable()) {
                // 已保存但从未被校对（旧版“无优化可跑即已保存”固化）：补跑一轮校对
                if (path == m_ctx.currentVideoPath()) {
                    if (!quiet)
                        emit notifyUser(QStringLiteral("该视频字幕尚未 AI 校对，正在补跑优化"),
                                        4000);
                    polishSubtitles(path);
                } else {
                    queueSubtitleGeneration(path, quiet); // 非当前片入队「优化字幕」任务
                }
                return;
            }
            if (!quiet)
                emit notifyUser(
                    polished ? QStringLiteral("字幕已保存（识别+优化完毕），无需重新生成")
                             : QStringLiteral("该视频已有字幕（可直接叠加/编辑）"),
                    4000);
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
    // 非当前视频：后台整段生成（已有一条同视频的字幕任务排队/执行中，则不重复加入）
    // 已识别未优化或已保存但从未校对：只补一条「优化字幕」任务，不重复识别
    if (m_taskMgr && SubtitleStore::instance().hasCues(path)
        && SubtitleStore::instance().isRecognized(path)
        && (!SubtitleStore::instance().isComplete(path)
            || !SubtitleStore::instance().isPolished(path))) {
        // 清掉历史的“已完成优化”行：优化器此前不可用/未校对的成稿允许重新入队
        m_taskMgr->removeCompletedTasks(path, TaskOp::Polish);
        m_ctx.enqueue({path}, TaskOp::Polish, QString(), quiet);
        Logger::instance().info(QStringLiteral("已加入队列优化字幕（识别已完成，跳过识别）：%1")
                                    .arg(QFileInfo(path).fileName()));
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
