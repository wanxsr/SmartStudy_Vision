#include "taskmanager.h"

#include "asrengine.h"
#include "asrhelpers.h"
#include "cardgenerator.h"
#include "cardstore.h"
#include "clipdetector.h"
#include "clipfinder.h"
#include "clipstore.h"
#include "mediautils.h"
#include "denoisepreset.h"
#include "remaster.h"
#include "framegrabber.h"
#include "frameocr.h"
#include "historystore.h"
#include "docassetstore.h"
#include "keyframepicker.h"
#include "knowledgeextractor.h"
#include "knowledgestore.h"
#include "llmutils.h"
#include "logger.h"
#include "mindmapgenerator.h"
#include "mindmapstore.h"
#include "pdfaligner.h"
#include "pdfdocstore.h"
#include "pdfparser.h"
#include "processregistry.h"
#include "segmenter.h"
#include "settingsdialog.h"
#include "subtitlestore.h"
#include "documentstore.h"
#include "quizgenerator.h"
#include "summarygenerator.h"
#include "subtitletranslator.h"
#include "textpolisher.h"

#include <QElapsedTimer>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>

namespace {

// 这些任务要读整片字幕，必须等该视频字幕识别完整才可执行（在队列里等待）
bool needsCompleteSubtitles(TaskOp op)
{
    return op == TaskOp::Summary || op == TaskOp::Polish || op == TaskOp::Knowledge
           || op == TaskOp::Cards || op == TaskOp::Quiz || op == TaskOp::Translate;
}

// 断点处抓帧（【已上移共享】：实现见 src/kb/framegrabber.cpp，内容总结与知识卡片共用）。
// 这里是内容总结的薄包装：720 宽喂视觉模型，帧存 %TEMP%（临时用，与历史行为一致）。
QVector<QPair<qint64, QString>> captureBreakpointFrames(const QString &ff,
                                                        const QString &video,
                                                        const QVector<Clip> &clips)
{
    const QString dirName = QString::fromUtf8(
        QCryptographicHash::hash(video.toUtf8(), QCryptographicHash::Md5).toHex().left(12));
    const QString dir = QDir::temp().filePath(QStringLiteral("ssv_sum_frames_%1").arg(dirName));
    return FrameGrabber::grabFrames(ff, video, clips, kVisionMaxFrames, 720, dir);
}

// 知识卡片抓帧上限（缩略图/OCR 用；比总结的 5 帧宽，因逐批 OCR 不受单请求 5 帧限制，
// 只控总成本：多于 12 个断点按时间均匀取样）
constexpr int kCardMaxFrames = 12;

} // namespace
#include <QtConcurrent>

TaskManager::TaskManager(QObject *parent)
    : QObject(parent)
{
}

int TaskManager::totalCount() const
{
    int n = 0;
    for (const TaskItem &t : m_tasks)
        if (!t.live && (t.state == TaskState::Queued || t.state == TaskState::Running))
            ++n;
    return n;
}

int TaskManager::liveTaskId(const QString &path, TaskOp op) const
{
    for (const TaskItem &t : m_tasks)
        if (t.live && t.path == path && t.op == op)
            return t.id;
    return -1;
}

int TaskManager::taskIndex(int id) const
{
    for (int i = 0; i < m_tasks.size(); ++i)
        if (m_tasks.at(i).id == id)
            return i;
    return -1;
}

TaskAddResult TaskManager::addTasks(const QStringList &paths, TaskOp op, const QString &arg,
                                    const QVector<TaskOp> &waitOps)
{
    TaskAddResult result;
    const bool repeatable = repeatableAfterDone(op);
    for (const QString &p : paths) {
        if (p.isEmpty())
            continue;
        // 去重：同一(路径+操作)若已在排队/执行中，或已经成功过(含已完成行)，都不再重复加入，
        // 避免重复占用 CPU/API；失败/取消允许重试，「清空已完成」后也可重跑。
        // 例外见 repeatableAfterDone()（断点类/总结/降噪/卡片/知识点/导图）。
        int blockedBy = 0; // 1=已在排队或执行中，2=已完成
        for (const TaskItem &t : m_tasks) {
            if (t.path != p || t.op != op)
                continue;
            if (t.state == TaskState::Queued || t.state == TaskState::Running) {
                blockedBy = 1;
                break;
            }
            if (t.state == TaskState::Ok && !repeatable) {
                blockedBy = 2;
                break;
            }
        }
        if (blockedBy == 1) {
            ++result.pending;
            continue;
        }
        if (blockedBy == 2) {
            ++result.completed;
            continue;
        }
        TaskItem item;
        item.id = m_nextId++;
        item.path = p;
        item.op = op;
        item.arg = arg;
        item.waitOps = waitOps;
        if (!waitOps.isEmpty()) {
            // 带前置门任务入队即见等待文案（门解除后由 beginXxx 的正常状态文案接管）
            item.info = QStringLiteral("等待前置任务完成…");
        }
        m_tasks.append(item);
        ++result.added;
        // 注意：识别完成后不再自动追加「优化字幕」任务——字幕校对改为用户手动触发
        //（工具 → AI 优化字幕 / 课程列表右键），避免每部新片都白跑数分钟本地 LLM。
    }
    if (result.added == 0) {
        if (result.completed > 0)
            Logger::instance().info(QStringLiteral("无新任务：%1 已完成过，未重复加入")
                                        .arg(taskOpName(op)));
        else if (result.pending > 0)
            Logger::instance().info(
                QStringLiteral("无新任务：%1 已有同项在排队/执行").arg(taskOpName(op)));
        return result;
    }
    emit tasksChanged();
    Logger::instance().info(
        QStringLiteral("加入 %1 个批量任务：%2").arg(result.added).arg(taskOpName(op)));
    if (!isRunning())
        start();
    return result;
}

int TaskManager::addLiveTask(const QString &path, const QString &info, TaskOp op)
{
    const int existing = liveTaskId(path, op);
    if (existing >= 0) {
        setStatus(existing, TaskState::Running, info);
        return existing;
    }
    TaskItem item;
    item.id = m_nextId++;
    item.path = path;
    item.op = op;
    item.state = TaskState::Running;
    item.info = info;
    item.live = true;
    m_tasks.append(item);
    emit tasksChanged();
    return item.id;
}

void TaskManager::updateTask(int id, TaskState state, const QString &info)
{
    setStatus(id, state, info);
}

void TaskManager::start()
{
    if (isRunning() || m_tasks.isEmpty())
        return;
    m_cancelled = false;
    processNext();
}

// 退出/关闭时无条件中止所有在跑子进程与留队任务（closeEvent 调用）
void TaskManager::stopAll()
{
    m_cancelled = true;
    if (m_summaryGen)
        m_summaryGen->stop();
    if (m_clipFinder)
        m_clipFinder->stop();
    m_clipAiStage = ClipAiStage::Idle;
    m_pendingLocalClips.clear();
    if (m_knowledgeExtractor)
        m_knowledgeExtractor->stop();
    if (m_cardGen)
        m_cardGen->stop();
    if (m_mindMapGen)
        m_mindMapGen->stop();
    if (m_keyframePicker)
        m_keyframePicker->stop();
    if (m_quizGen)
        m_quizGen->stop();
    if (m_frameOcr)
        m_frameOcr->stop();
    if (m_polisher)
        m_polisher->stop(); // 队列优化任务走在线请求、不在 ProcessRegistry，须显式停（作废在途请求与排队块）
    if (m_translator)
        m_translator->stop(); // 作废在途翻译请求与排队块
    if (m_denoiseProc) {
        m_denoiseProc->kill();
        m_denoiseProc->deleteLater();
        m_denoiseProc = nullptr;
    }
    if (m_pdfParser)
        m_pdfParser->stop(); // PDF 解析（后台抽取代次作废 + 在途扫描页 OCR 中止）
    if (m_remasterPipe)
        m_remasterPipe->cancel(); // 析构链在 TaskManager 销毁时等待工作线程自然结束
    abortRest();
}

void TaskManager::removeTasks(const QList<int> &ids)
{
    bool changed = false;
    for (int id : ids) {
        const int idx = taskIndex(id);
        if (idx < 0)
            continue;
        TaskItem &item = m_tasks[idx];
        const QString p = item.path;
        const bool wasLive = item.live;
        if (item.state == TaskState::Running) {
            // 进行中的批量任务（字幕/断点/静音）不可移除；
            // 监视型实时字幕、总结、AI 自动断点、知识点抽取 可移除（LLM 类需先停对应请求）
            // 例外：断点检测在"等云端起名"阶段是可中止的，走 cancelTask 才能真正停掉
            const bool clipWaiting = item.op == TaskOp::Clip
                                     && m_clipAiStage == ClipAiStage::LabelLocal;
            if (!wasLive && !clipWaiting && item.op != TaskOp::Summary
                && item.op != TaskOp::AiClip && item.op != TaskOp::Knowledge
                && item.op != TaskOp::Cards && item.op != TaskOp::MindMap
                && item.op != TaskOp::Keyframes && item.op != TaskOp::Quiz
                && item.op != TaskOp::ParsePdf)
                continue;
            if (!wasLive && item.op == TaskOp::Summary && m_summaryGen)
                m_summaryGen->stop();
            if (!wasLive && item.op == TaskOp::AiClip && m_clipFinder)
                m_clipFinder->stop();
            if (!wasLive && item.op == TaskOp::AiClip)
                m_clipAiStage = ClipAiStage::Idle;
            if (clipWaiting) {
                if (m_clipFinder)
                    m_clipFinder->stop();
                m_clipAiStage = ClipAiStage::Idle;
                m_pendingLocalClips.clear();
            }
            if (!wasLive && item.op == TaskOp::Knowledge && m_knowledgeExtractor)
                m_knowledgeExtractor->stop();
            if (!wasLive && item.op == TaskOp::Cards && m_cardGen)
                m_cardGen->stop();
            if (!wasLive && item.op == TaskOp::Cards && m_frameOcr)
                m_frameOcr->stop();
            if (!wasLive && item.op == TaskOp::MindMap && m_mindMapGen)
                m_mindMapGen->stop();
            if (!wasLive && item.op == TaskOp::Keyframes && m_keyframePicker)
                m_keyframePicker->stop();
            if (!wasLive && item.op == TaskOp::Quiz && m_quizGen)
                m_quizGen->stop();
            if (!wasLive && item.op == TaskOp::ParsePdf && m_pdfParser)
                m_pdfParser->stop();
            if (m_runningId == id)
                m_runningId = -1; // 被移除的进行中任务：清掉调度游标，让 processNext 继续
        }
        m_tasks.removeAt(idx);
        if (wasLive)
            emit liveTaskRemoved(p);
        changed = true;
    }
    if (changed) {
        emit tasksChanged();
        processNext(); // 可能因移除 live/总结任务而解锁了「等字幕」的总结任务
    }
}

void TaskManager::clearFinished()
{
    bool changed = false;
    for (int i = m_tasks.size() - 1; i >= 0; --i) {
        const TaskState s = m_tasks.at(i).state;
        if (s == TaskState::Ok || s == TaskState::Failed || s == TaskState::Cancelled) {
            m_tasks.removeAt(i);
            changed = true;
        }
    }
    if (changed)
        emit tasksChanged();
}

int TaskManager::removeCompletedTasks(const QString &path, TaskOp op)
{
    QList<int> ids;
    for (const TaskItem &t : m_tasks)
        if (t.path == path && t.op == op && t.state == TaskState::Ok)
            ids << t.id;
    if (ids.isEmpty())
        return 0;
    removeTasks(ids);
    return ids.size();
}

bool TaskManager::hasPendingSubtitleFor(const QString &path) const
{
    // 该视频仍有排队/执行中的字幕生成（含当前片实时识别的 live 行）→ 总结必须先等它
    for (const TaskItem &t : m_tasks)
        if (t.path == path && t.op == TaskOp::Subtitle
            && (t.state == TaskState::Queued || t.state == TaskState::Running))
            return true;
    return false;
}

bool TaskManager::hasPendingOpFor(const QString &path, const QVector<TaskOp> &waitOps) const
{
    for (const TaskItem &t : m_tasks) {
        if (t.path != path
            || (t.state != TaskState::Queued && t.state != TaskState::Running))
            continue;
        for (TaskOp op : waitOps)
            if (t.op == op)
                return true;
    }
    return false;
}

void TaskManager::processNext()
{
    // 已请求取消：不再执行剩余任务
    if (m_cancelled) {
        abortRest();
        return;
    }
    // 被“等字幕完整”/“等前置任务”卡住的任务：说明补一句等待提示（界面可见，不结束队列）
    for (const TaskItem &t : m_tasks) {
        if (t.state != TaskState::Queued)
            continue;
        if (needsCompleteSubtitles(t.op) && hasPendingSubtitleFor(t.path))
            setStatus(t.id, TaskState::Queued, QStringLiteral("等待该视频字幕识别完整…"));
        else if (!t.waitOps.isEmpty() && hasPendingOpFor(t.path, t.waitOps))
            setStatus(t.id, TaskState::Queued, QStringLiteral("等待前置任务完成…"));
    }
    int runnableId = -1;
    bool anyQueued = false;
    for (const TaskItem &t : m_tasks) {
        if (t.state != TaskState::Queued)
            continue;
        anyQueued = true;
        if (t.live)
            continue;
        if (needsCompleteSubtitles(t.op) && hasPendingSubtitleFor(t.path))
            continue; // 字幕未完整：留在队列等
        if (!t.waitOps.isEmpty() && hasPendingOpFor(t.path, t.waitOps))
            continue; // 前置任务未出队列：留在队列等
        runnableId = t.id;
        break;
    }
    if (runnableId >= 0) {
        runTask(runnableId);
        return;
    }
    if (anyQueued) {
        // 还有排队任务但全被阻塞（等字幕/等前置任务）：不结束队列，等完成事件再唤醒
        m_runningId = -1;
        emit runningChanged(false);
        return;
    }
    // 队列真正结束
    emit runningChanged(false);
    emit queueFinished(m_cancelled);
    m_runningId = -1;
    Logger::instance().info(
        QStringLiteral("批量任务队列结束，共完成 %1 项").arg(m_done));
}

void TaskManager::runTask(int id)
{
    const int idx = taskIndex(id);
    if (idx < 0)
        return;
    TaskItem &item = m_tasks[idx];
    setRunningItem(id);
    item.state = TaskState::Running;
    item.info.clear();
    emit taskChanged(id);
    emit runningChanged(true);
    switch (item.op) {
    case TaskOp::Subtitle:
        beginSubtitle(item);
        break;
    case TaskOp::Clip:
        beginClip(item);
        break;
    case TaskOp::Summary:
        beginSummary(item);
        break;
    case TaskOp::AiClip:
        beginAiClip(item);
        break;
    case TaskOp::Polish:
        beginPolish(item);
        return;
    case TaskOp::Translate:
        beginTranslate(item);
        break;
    case TaskOp::Denoise:
        beginDenoise(item);
        break;
    case TaskOp::Remaster:
        beginRemaster(item);
        break;
    case TaskOp::ParsePdf:
        beginParsePdf(item);
        break;
    case TaskOp::PaperTranslateWhole:
        beginPaperTranslateWhole(item);
        break;
    case TaskOp::Knowledge:
        beginKnowledge(item);
        break;
    case TaskOp::Cards:
        beginCards(item);
        break;
    case TaskOp::MindMap:
        beginMindMap(item);
        break;
    case TaskOp::Keyframes:
        beginKeyframes(item);
        break;
    case TaskOp::Quiz:
        beginQuiz(item);
        break;
    }
}

void TaskManager::beginSubtitle(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    // 引擎就绪预检：不齐则快速失败并给指引（只查文件存在性，无进程启动，GUI 线程可承受），
    // 避免排满整片窗口逐个空转
    QString engineWhy;
    if (!asrEngineReady(&engineWhy)) {
        finishTask(id, false,
                   QStringLiteral("识别引擎未就绪：%1（设置→引擎 可检查模型路径）").arg(engineWhy));
        return;
    }
    // 任务前的字幕快照（须在清标志之前抓）：取消时恢复原状。取消路径原来是
    // removeCues——把任务开始前就存在的字幕（磁盘缓存装载的部分进度 / 用户编辑过的
    // 成稿）一并从内存清掉
    const QVector<Subtitle::Cue> snapshot = SubtitleStore::instance().cues(path);
    const bool snapRecognized = SubtitleStore::instance().isRecognized(path);
    const bool snapComplete = SubtitleStore::instance().isComplete(path);
    const bool snapPolished = SubtitleStore::instance().isPolished(path);
    SubtitleStore::instance().setRecognized(path, false); // 识别中：未识别完整
    SubtitleStore::instance().setComplete(path, false);   // 识别中：更未“已保存”
    // 引擎实例先建好并挂到成员：cancelTask 需要能对在跑的识别发取消请求（杀进度）
    m_subEngine = createAsrEngine();
    m_subCancelRequested.store(false); // 引擎 runRange 入口会重置自身标志，取消与否须在此另记一份
    // 重活放入后台线程：ffmpeg 探测时长 + 引擎生成，结束后把结果传回 GUI 线程
    const auto future = QtConcurrent::run(
        [this, id, path, engine = m_subEngine, snapshot, snapRecognized, snapComplete,
         snapPolished]() {
        const qint64 dur = fetchDurationMs(path);
        if (dur <= 0) {
            QMetaObject::invokeMethod(
                this,
                [this, id, path]() {
                    finishTask(id, false,
                               QStringLiteral("获取视频时长失败（需要本机 ffmpeg）"));
                },
                Qt::QueuedConnection);
            return;
        }
        // 音频轨预检：无音轨的视频切片必失败，明确报因而不是空转出"零字幕成功"
        if (!AsrHelpers::hasAudioStream(path, MediaUtils::findFfmpeg())) {
            QMetaObject::invokeMethod(
                this,
                [this, id, path]() {
                    finishTask(id, false,
                               QStringLiteral("该视频没有音频轨，无法识别字幕"));
                    Logger::instance().warn(
                        QStringLiteral("识别字幕：无音频轨，任务失败：%1")
                            .arg(QFileInfo(path).fileName()));
                },
                Qt::QueuedConnection);
            return;
        }
        // 流水线：识别一条就往 GUI 推一次(节流)，播放画面"边识别边叠加"，
        // 后台识别进度天然跑在播放进度之前，观感即字幕先于语音到达
        QVector<Subtitle::Cue> partial;
        QElapsedTimer pushClock;
        pushClock.start();
        qint64 lastPush = 0;
        const QVector<Subtitle::Cue> cues = engine->run(
            path, dur, [this, id](int pct, const QString &step) {
                QMetaObject::invokeMethod(
                    this,
                    [this, id, pct, step]() {
                        setStatus(id, TaskState::Running,
                                  QStringLiteral("%1 %2%").arg(step).arg(pct));
                    },
                    Qt::QueuedConnection);
            },
            [this, id, path, &partial, &pushClock, &lastPush](const Subtitle::Cue &cue) {
                partial << cue;
                const qint64 now = pushClock.elapsed();
                if (now - lastPush < 400) // 节流：最多 400ms 推一次，避免刷爆 GUI 事件队列
                    return;
                lastPush = now;
                emitSubtitlePartial(path, partial);
            });
        // 取消：run 中途被 requestCancel 打断 → 丢弃全部进度（含已流式写入的部分条目）。
        // 「优化字幕」已改为手动任务，不属于本次识别、不能被连带移除。
        const bool cancelled = m_subCancelRequested || engine->cancelRequested();
        if (cancelled)
            partial.clear();
        QMetaObject::invokeMethod(
            this,
            [this, id, path, engine, cues, cancelled, snapshot, snapRecognized, snapComplete,
             snapPolished]() {
                if (m_subEngine == engine)
                    m_subEngine = nullptr;
                delete engine;
                if (cancelled) {
                    // 恢复任务前的字幕与状态（无字幕则清干净），识别进度全部丢弃
                    if (snapshot.isEmpty())
                        SubtitleStore::instance().removeCues(path);
                    else
                        SubtitleStore::instance().setCues(path, snapshot);
                    SubtitleStore::instance().setRecognized(path, snapRecognized);
                    SubtitleStore::instance().setComplete(path, snapComplete);
                    SubtitleStore::instance().setPolished(path, snapPolished);
                    finishCancelled(id, QStringLiteral("用户取消，已丢弃识别进度"));
                    return;
                }
                const int n = cues.size();
                if (n > 0)
                    SubtitleStore::instance().setCues(path, cues);
                finishTask(id, n > 0,
                           n > 0 ? QStringLiteral("已生成 %1 条字幕").arg(n)
                                 : QStringLiteral("引擎未返回结果，任务失败"));
            },
            Qt::QueuedConnection);
    });
    Q_UNUSED(future);
}

void TaskManager::emitSubtitlePartial(const QString &path, QVector<Subtitle::Cue> cues)
{
    QMetaObject::invokeMethod(
        this,
        [this, path, cues]() {
            SubtitleStore::instance().setCues(path, cues);
            emit subtitlePartial(path);
        },
        Qt::QueuedConnection);
}


void TaskManager::beginClip(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!SubtitleStore::instance().hasCues(path)) {
        finishTask(id, false, QStringLiteral("该视频没有字幕，无法做段落断点检测"));
        return;
    }
    // 段落断点只依赖字幕文本，纯计算，放入后台线程避免卡界面
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    const QStringList keywords = QStringList{item.arg}; // 空串=按段落空档自动切分
    const auto future = QtConcurrent::run([this, id, path, cues, keywords]() {
        const QVector<Clip> clips = detectKeywordClips(cues, keywords);
        const int n = clips.size();
        QMetaObject::invokeMethod(
            this,
            [this, id, path, clips, n, cues]() {
                if (runningIdIfOp(TaskOp::Clip) != id)
                    return; // 任务已被取消/移除：不落库
                if (n == 0) {
                    finishTask(id, true, QStringLiteral("未发现明显段落间隔"));
                    return;
                }
                const Clip::Type type = clips.constFirst().type;
                // 本地只给位置不给含义：配了 Key 就让云端给这些位置起名，
                // 断点表才能一眼看懂（起名失败不影响断点本身，保留默认标签落库）
                if (m_clipFinder && m_clipFinder->available()) {
                    m_clipAiStage = ClipAiStage::LabelLocal;
                    m_pendingLocalClips = clips;
                    m_pendingLocalType = type;
                    QVector<qint64> positions;
                    positions.reserve(clips.size());
                    for (const Clip &c : clips)
                        positions << c.start;
                    m_clipFinder->labelAsync(path, cues, positions);
                    return; // 收尾在 finished/failed 回调里
                }
                ClipStore::instance().replaceGenerated(path, clips, type);
                finishTask(id, true, QStringLiteral("新增 %1 个断点").arg(n));
            },
            Qt::QueuedConnection);
    });
    Q_UNUSED(future);
}

void TaskManager::beginSummary(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!m_summaryGen) {
        // 单个实例串行复用：同一时刻至多一个总结在跑
        m_summaryGen = new SummaryGenerator(this);
        connect(m_summaryGen, &SummaryGenerator::stateChanged, this,
                [this](const QString &info) {
                    setStatus(runningIdIfOp(TaskOp::Summary), TaskState::Running, info);
                });
        // 流式增量：守卫后原样转发给主窗口（由它按当前显示的视频决定要不要刷面板）
        connect(m_summaryGen, &SummaryGenerator::partial, this,
                [this](const QString &path, const QString &markdown) {
                    if (runningIdIfOp(TaskOp::Summary) < 0)
                        return; // 已被取消/收尾：迟到信号忽略
                });
        connect(m_summaryGen, &SummaryGenerator::finished, this,
                [this](const QString &, const QString &markdown) {
                    const int rid = runningIdIfOp(TaskOp::Summary);
                    if (rid < 0)
                        return; // 已被取消/收尾：迟到信号忽略
                    finishTask(rid, true, QStringLiteral("已生成总结"), markdown);
                });
        connect(m_summaryGen, &SummaryGenerator::failed, this,
                [this](const QString &, const QString &reason) {
                    const int rid = runningIdIfOp(TaskOp::Summary);
                    if (rid < 0)
                        return;
                    finishTask(rid, false, reason);
                });
    }
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    if (cues.isEmpty()) {
        finishTask(id, false, QStringLiteral("该视频还没有字幕，无法生成总结"));
        return;
    }
    // 结合断点画面：抓取人工/AI 断点处的帧，交给视觉模型一起总结（在线视觉模型，如 glm-4v-flash）
    if (item.arg == QStringLiteral("frames")) {
        const QString ff = MediaUtils::findFfmpeg();
        const QVector<Clip> clips = ClipStore::instance().clips(path);
        QVector<Clip> frameClips;
        for (const Clip &c : clips)
            if (c.isFrameSource())
                frameClips.append(c);
        if (frameClips.isEmpty() || ff.isEmpty()) {
            // 无断点/无 ffmpeg：退回纯文本总结
            setStatus(id, TaskState::Running, QStringLiteral("生成总结…"));
            m_summaryGen->generateAsync(path, cues);
            return;
        }
        setStatus(id, TaskState::Running, QStringLiteral("截取断点画面…"));
        const auto future = QtConcurrent::run([this, id, path, ff, frameClips, cues]() {
            const auto frames = captureBreakpointFrames(ff, path, frameClips);
            QMetaObject::invokeMethod(
                this,
                [this, id, path, cues, frames]() {
                    if (m_runningId != id)
                        return; // 已被取消：抓帧结果丢弃
                    m_summaryGen->generateAsync(path, cues, frames);
                },
                Qt::QueuedConnection);
        });
        Q_UNUSED(future);
        return;
    }
    setStatus(id, TaskState::Running, QStringLiteral("生成总结…"));
    m_summaryGen->generateAsync(path, cues);
}

void TaskManager::beginAiClip(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!m_clipFinder) {
        m_clipFinder = new AiClipFinder(this);
        connect(m_clipFinder, &AiClipFinder::stateChanged, this,
                [this](const QString &info) {
                    const TaskOp op = m_clipAiStage == ClipAiStage::LabelLocal
                                          ? TaskOp::Clip
                                          : TaskOp::AiClip;
                    setStatus(runningIdIfOp(op), TaskState::Running, info);
                });
        connect(m_clipFinder, &AiClipFinder::finished, this,
                [this](const QString &p, const QVector<QPair<qint64, QString>> &boundaries) {
                    if (m_clipAiStage == ClipAiStage::LabelLocal) {
                        // 本地检测结果回来了标签：按位置贴上去，AI 漏掉的位置保留默认标签
                        const int rid = runningIdIfOp(TaskOp::Clip);
                        m_clipAiStage = ClipAiStage::Idle;
                        if (rid < 0) {
                            m_pendingLocalClips.clear();
                            return; // 已被取消：丢弃
                        }
                        QHash<qint64, QString> byPos;
                        for (const auto &b : boundaries)
                            byPos.insert(b.first, b.second);
                        for (Clip &c : m_pendingLocalClips) {
                            const QString label = byPos.value(c.start);
                            if (!label.isEmpty())
                                c.label = label;
                        }
                        const int n = m_pendingLocalClips.size();
                        const int named = byPos.size();
                        ClipStore::instance().replaceGenerated(p, m_pendingLocalClips,
                                                               m_pendingLocalType);
                        m_pendingLocalClips.clear();
                        finishTask(rid, true,
                                   QStringLiteral("新增 %1 个断点（AI 已命名 %2 个）")
                                       .arg(n).arg(named));
                        return;
                    }
                    const int rid = runningIdIfOp(TaskOp::AiClip);
                    m_clipAiStage = ClipAiStage::Idle;
                    if (rid < 0)
                        return; // 已被取消/收尾：迟到信号忽略
                    QVector<Clip> clips;
                    clips.reserve(boundaries.size());
                    for (const auto &b : boundaries) {
                        Clip c;
                        c.start = b.first;
                        c.end = 0;
                        c.type = Clip::Ai;
                        c.label = b.second;
                        clips << c;
                    }
                    if (!clips.isEmpty()) // 重跑替换上一次的 AI 断点（手动/关键词/段落断点保留）
                        ClipStore::instance().replaceGenerated(p, clips, Clip::Ai);
                    finishTask(rid, true,
                               QStringLiteral("AI 识别出 %1 个关键断点").arg(clips.size()));
                });
        connect(m_clipFinder, &AiClipFinder::failed, this,
                [this](const QString &p, const QString &reason) {
                    if (m_clipAiStage == ClipAiStage::LabelLocal) {
                        // 起名失败只是少了个标签，断点本身照常落库
                        const int rid = runningIdIfOp(TaskOp::Clip);
                        m_clipAiStage = ClipAiStage::Idle;
                        if (rid < 0) {
                            m_pendingLocalClips.clear();
                            return;
                        }
                        const int n = m_pendingLocalClips.size();
                        ClipStore::instance().replaceGenerated(p, m_pendingLocalClips,
                                                               m_pendingLocalType);
                        m_pendingLocalClips.clear();
                        Logger::instance().warn(
                            QStringLiteral("断点 AI 命名失败，保留默认标签：%1").arg(reason));
                        finishTask(rid, true,
                                   QStringLiteral("新增 %1 个断点（AI 命名失败，保留默认标签）")
                                       .arg(n));
                        return;
                    }
                    const int rid = runningIdIfOp(TaskOp::AiClip);
                    m_clipAiStage = ClipAiStage::Idle;
                    if (rid < 0)
                        return;
                    finishTask(rid, false, reason);
                });
    }
    if (!SubtitleStore::instance().hasCues(path)) {
        finishTask(id, false, QStringLiteral("该视频没有字幕，无法 AI 自动标签"));
        return;
    }
    m_clipAiStage = ClipAiStage::AutoDetect;
    setStatus(id, TaskState::Running, QStringLiteral("AI 自动标签…"));
    // item.arg 是面板关键词框的内容：作为"关注点"引导 AI；留空=自动按题目/知识点切分。
    // 时长探测（同步跑 ffmpeg，最长 10s）放后台线程，回 GUI 后再发起云端查找
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    const QString guidance = item.arg;
    (void)QtConcurrent::run([this, id, path, cues, guidance]() {
        const qint64 dur = fetchDurationMs(path);
        QMetaObject::invokeMethod(
            this,
            [this, id, path, cues, guidance, dur]() {
                if (runningIdIfOp(TaskOp::AiClip) != id)
                    return; // 已被取消/收尾：迟到结果丢弃
                m_clipFinder->findAsync(path, cues, guidance, dur);
            },
            Qt::QueuedConnection);
    });
}

// ---- 生成思维导图（知识地图阶段2：总结+知识点+卡片+断点 → 云端层级导图）----

void TaskManager::beginMindMap(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!m_mindMapGen) {
        // 单个实例串行复用：同一时刻至多一个思维导图生成在跑
        m_mindMapGen = new MindMapGenerator(this);
        connect(m_mindMapGen, &MindMapGenerator::stateChanged, this,
                [this](const QString &info) {
                    setStatus(runningIdIfOp(TaskOp::MindMap), TaskState::Running, info);
                });
        connect(m_mindMapGen, &MindMapGenerator::finished, this,
                [this](const QString &p, const MindMap::Node &root) {
                    const int rid = runningIdIfOp(TaskOp::MindMap);
                    if (rid < 0)
                        return; // 已被取消/收尾：迟到信号忽略
                    // 抢救旧图里的手动节点（source=Manual）挂回新图：
                    // 与新图一级分支同名者并入其下，否则挂根——用户补充不因重跑而丢
                    MindMap::Node merged = root;
                    MindMap::Node old;
                    if (MindMapStore::instance().get(p, &old)) {
                        const QVector<MindMap::Node> manuals = MindMap::takeManualNodes(old);
                        MindMap::mergeManualNodes(merged, manuals);
                    }
                    if (!MindMapStore::instance().set(p, merged, m_mindMapSrcHash)) {
                        finishTask(rid, false, QStringLiteral("思维导图写入本地库失败"));
                        return;
                    }
                    finishTask(rid, true,
                               QStringLiteral("思维导图已生成（%1 个节点）")
                                   .arg(MindMap::nodeCount(merged)));
                });
        connect(m_mindMapGen, &MindMapGenerator::failed, this,
                [this](const QString &, const QString &reason) {
                    const int rid = runningIdIfOp(TaskOp::MindMap);
                    if (rid < 0)
                        return;
                    finishTask(rid, false, reason);
                });
    }

    // 材料一：内容总结（视频被改动则旧总结作废，与知识点抽取口径一致）
    QString summary;
    qint64 size = 0;
    qint64 mtime = 0;
    if (HistoryStore::instance().summaryTextFor(path, &summary, &size, &mtime)) {
        const QFileInfo fi(path);
        if (!fi.exists() || fi.size() != size
            || fi.lastModified().toMSecsSinceEpoch() != mtime) {
            HistoryStore::instance().removeSummary(path);
            summary.clear();
        }
    }
    // 材料二：知识点
    const QVector<KnowledgePoint> points = KnowledgeStore::instance().all();
    QVector<KnowledgePoint> myPoints;
    for (const KnowledgePoint &p : points)
        if (p.path == path)
            myPoints << p;
    // 材料三：分段卡（直接查库，无内存缓存）
    const QVector<KnowledgeCard> cards = CardStore::instance().cardsFor(path);
    // 材料四：断点标签
    ClipStore::instance().loadClips(path);
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    QVector<QPair<qint64, QString>> clipItems;
    clipItems.reserve(clips.size());
    for (const Clip &c : clips)
        if (!c.label.trimmed().isEmpty())
            clipItems << qMakePair(c.start, c.label);

    // 材料门禁（与 buildMaterialLines 同口径：卡片只有带标题的分段卡进导图）。
    // 修复：此前门禁漏了卡片——只有卡片没有总结/知识点/断点的视频会被误判"没有可用材料"
    int usableCards = 0;
    for (const KnowledgeCard &c : cards)
        if (c.type == KnowledgeCard::Segment && !c.title.trimmed().isEmpty())
            ++usableCards;
    if (summary.trimmed().isEmpty() && myPoints.isEmpty() && clipItems.isEmpty()
        && usableCards == 0) {
        finishTask(id, false,
                   QStringLiteral("没有可用材料：请先生成内容总结/知识卡片，或为该视频添加断点"));
        return;
    }

    // 材料指纹（总结+知识点数+卡片数+断点标签摘要）：知识页比对同一指纹，
    // 材料变了提示重新生成。掺标签摘要：重打标签后导图不再悄悄变旧（2026-10-18）
    QString clipDigest;
    for (const Clip &c : clips)
        if (!c.label.trimmed().isEmpty())
            clipDigest += QStringLiteral("%1|%2;").arg(c.start).arg(c.label.trimmed());
    m_mindMapSrcHash = MindMap::materialFingerprint(summary, myPoints.size(), cards.size(),
                                                    clipDigest);

    const QVector<MindMapGenerator::MaterialLine> lines =
        MindMapGenerator::buildMaterialLines(summary, myPoints, cards, clipItems);
    setStatus(id, TaskState::Running, QStringLiteral("整理思维导图…"));
    m_mindMapGen->generateAsync(path, lines);
}

void TaskManager::beginKnowledge(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!m_knowledgeExtractor) {
        // 单个实例串行复用：同一时刻至多一个知识点抽取在跑
        m_knowledgeExtractor = new KnowledgeExtractor(this);
        connect(m_knowledgeExtractor, &KnowledgeExtractor::stateChanged, this,
                [this](const QString &info) {
                    setStatus(runningIdIfOp(TaskOp::Knowledge), TaskState::Running, info);
                });
        connect(m_knowledgeExtractor, &KnowledgeExtractor::finished, this,
                [this](const QString &p, const QVector<KnowledgePoint> &points) {
                    const int rid = runningIdIfOp(TaskOp::Knowledge);
                    if (rid < 0)
                        return; // 已被取消/收尾：迟到信号忽略
                    const int n = KnowledgeStore::instance().replaceFor(p, points);
                    if (n < 0) {
                        finishTask(rid, false, QStringLiteral("知识点写入本地库失败"));
                        return;
                    }
                    finishTask(rid, true, QStringLiteral("提取 %1 个知识点").arg(n));
                });
        connect(m_knowledgeExtractor, &KnowledgeExtractor::failed, this,
                [this](const QString &, const QString &reason) {
                    const int rid = runningIdIfOp(TaskOp::Knowledge);
                    if (rid < 0)
                        return;
                    finishTask(rid, false, reason);
                });
    }

    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    if (cues.isEmpty()) {
        finishTask(id, false, QStringLiteral("该视频还没有字幕，无法抽取知识点"));
        return;
    }

    // 材料一：内容总结（视频被改动则旧总结作废，与主窗口回填口径一致）
    QString summary;
    qint64 size = 0;
    qint64 mtime = 0;
    if (HistoryStore::instance().summaryTextFor(path, &summary, &size, &mtime)) {
        const QFileInfo fi(path);
        if (!fi.exists() || fi.size() != size
            || fi.lastModified().toMSecsSinceEpoch() != mtime) {
            HistoryStore::instance().removeSummary(path);
            summary.clear();
        }
    }
    // 材料二：知识卡片（分段卡的概括与详解是稳定的术语来源，含定义性表述）
    const QVector<KnowledgeCard> cards = CardStore::instance().cardsFor(path);
    // 材料三：断点标签（内存无缓存时先从库载入）
    ClipStore::instance().loadClips(path);
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    QVector<QPair<qint64, QString>> clipItems;
    clipItems.reserve(clips.size());
    for (const Clip &c : clips)
        if (!c.label.trimmed().isEmpty())
            clipItems << qMakePair(c.start, c.label);

    if (summary.trimmed().isEmpty() && cards.isEmpty() && clipItems.isEmpty()) {
        finishTask(id, false,
                   QStringLiteral("没有可用材料：请先生成内容总结，或为该视频添加断点"));
        return;
    }
    setStatus(id, TaskState::Running, QStringLiteral("抽取知识点…"));
    m_knowledgeExtractor->extractAsync(path, summary, clipItems, cards, cues);
}

// ---- 生成知识卡片（内容 Agent 主链路）----

void TaskManager::beginCards(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!m_cardGen) {
        // 单个实例串行复用：同一时刻至多一个知识卡片生成在跑
        m_cardGen = new CardGenerator(this);
        connect(m_cardGen, &CardGenerator::stateChanged, this, [this](const QString &info) {
            setStatus(runningIdIfOp(TaskOp::Cards), TaskState::Running, info);
        });
        connect(m_cardGen, &CardGenerator::finished, this,
                [this](const QString &p, const QVector<KnowledgeCard> &cards,
                       const QString &note) {
                    const int rid = runningIdIfOp(TaskOp::Cards);
                    if (rid < 0)
                        return; // 已被取消/收尾：迟到信号忽略
                    // 整批替换该视频的分段卡（重复生成不堆积，导出清单随旧卡一并清理）
                    const int n = CardStore::instance().replaceSegmentCards(p, cards);
                    if (n < 0) {
                        finishTask(rid, false, QStringLiteral("知识卡片写入本地库失败"));
                        return;
                    }
                    QString msg = QStringLiteral("已生成 %1 张知识卡片").arg(n);
                    if (!note.isEmpty())
                        msg += QStringLiteral("（%1）").arg(note); // 部分包失败：如实注明
                    // 知识点整合：概念/公式/例题卡同步刷新进知识点库
                    //（只动 source='cards' 的行，不碰「抽取知识点」的旧数据）
                    QVector<KnowledgePoint> points;
                    for (const KnowledgeCard &c : cards) {
                        if (c.subType != QLatin1String("concept")
                            && c.subType != QLatin1String("formula")
                            && c.subType != QLatin1String("example"))
                            continue;
                        KnowledgePoint pt;
                        pt.path = p;
                        pt.term = c.title;
                        pt.startMs = c.startMs;
                        pt.snippet = c.summary;
                        pt.source = QStringLiteral("cards");
                        points << pt;
                    }
                    if (!points.isEmpty()) {
                        KnowledgeStore::instance().replaceSourceFor(
                            p, QStringLiteral("cards"), points);
                    }
                    finishTask(rid, true, msg);
                });
        connect(m_cardGen, &CardGenerator::failed, this,
                [this](const QString &, const QString &reason) {
                    const int rid = runningIdIfOp(TaskOp::Cards);
                    if (rid < 0)
                        return;
                    finishTask(rid, false, reason);
                });
    }

    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    if (cues.isEmpty()) {
        finishTask(id, false, QStringLiteral("该视频还没有字幕，无法生成知识卡片"));
        return;
    }
    // 分段融合（设计模块 1）：字幕 + 各路断点信号（内存无缓存时先从库载入）。
    // 时长探测 + 融合计算（同步跑 ffmpeg，最长 10s）放后台线程，回 GUI 后继续生成流程
    ClipStore::instance().loadClips(path);
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    const QString arg = item.arg;
    (void)QtConcurrent::run([this, id, path, cues, clips, arg]() {
        const qint64 dur = fetchDurationMs(path);
        const auto segments = SegmentFusion::fuse(cues, clips, dur);
        QMetaObject::invokeMethod(
            this,
            [this, id, path, arg, segments]() {
                if (runningIdIfOp(TaskOp::Cards) != id)
                    return; // 已被取消/收尾：迟到结果丢弃
                beginCardsWithSegments(id, path, arg, segments);
            },
            Qt::QueuedConnection);
    });
}

// beginCards 的后半段：分段就绪后的截帧/生成流程（由 beginCards 的后台回调进入）
void TaskManager::beginCardsWithSegments(
    int id, const QString &path, const QString &arg,
    const QVector<SegmentFusion::ContentSegment> &segments)
{
    if (segments.isEmpty()) {
        finishTask(id, false, QStringLiteral("没有可分段的内容（无字幕区间）"));
        return;
    }
    setStatus(id, TaskState::Running, QStringLiteral("生成知识卡片…"));

    // arg=="frames"（结合断点画面）：截帧缩略图 → 云端画面文字 → 生成（二期管线）。
    // 三段异步用成员衔接（同一时刻至多一个 Cards 任务在跑，跑完/取消即清）。
    m_cardSegments = segments;
    m_cardFrames.clear();
    m_cardOcrTexts.clear();
    if (arg != QLatin1String("frames")) {
        proceedCards();
        return;
    }
    const QString ff = MediaUtils::findFfmpeg();
    QVector<Clip> frameClips;
    for (const Clip &c : ClipStore::instance().clips(path))
        if (c.isFrameSource())
            frameClips.append(c);
    if (frameClips.isEmpty() || ff.isEmpty()) {
        proceedCards(); // 没有可截帧的断点：退化纯文字生成
        return;
    }
    // 重活放工作线程；缩略图存 AppData（长期作卡片配图，不用 %TEMP%）
    setStatus(id, TaskState::Running, QStringLiteral("截取断点画面…"));
    QVector<Clip> frameClipsCopy = frameClips;
    (void)QtConcurrent::run([this, id, path, ff, frameClipsCopy]() {
        const auto frames = FrameGrabber::grabFrames(ff, path, frameClipsCopy,
                                                     kCardMaxFrames, 320,
                                                     FrameGrabber::thumbDirFor(path));
        QMetaObject::invokeMethod(
            this,
            [this, id, path, frames]() {
                if (m_runningId != id)
                    return; // 已被取消：抓帧结果丢弃
                m_cardFrames = frames;
                // OCR 缓存分拣：命中直接用，未命中的才发云端（视频被改动缓存自动作废）
                const QFileInfo fi(path);
                const qint64 vsize = fi.size();
                const qint64 vmtime = fi.lastModified().toMSecsSinceEpoch();
                QVector<FrameOcr::Frame> toRun;
                for (const auto &f : frames) {
                    QString text;
                    if (CardStore::instance().ocrFor(path, f.first, vsize, vmtime, &text))
                        m_cardOcrTexts.insert(f.first, text);
                    else
                        toRun.append(f);
                }
                if (toRun.isEmpty()) {
                    proceedCards(); // 全部命中缓存：零请求
                    return;
                }
                if (!m_frameOcr) {
                    m_frameOcr = new FrameOcr(this);
                    // 进度行（识别画面文字… 第 i/N 批）
                    connect(m_frameOcr, &FrameOcr::stateChanged, this,
                            [this](const QString &info) {
                                setStatus(runningIdIfOp(TaskOp::Cards), TaskState::Running,
                                          info);
                            });
                    // 识别完成：逐帧落 OCR 缓存（带视频 size/mtime 新鲜度）后继续生成
                    connect(m_frameOcr, &FrameOcr::finished, this,
                            [this](const QString &p,
                                   const QVector<QPair<qint64, QString>> &texts) {
                                const int rid = runningIdIfOp(TaskOp::Cards);
                                if (rid < 0)
                                    return; // 已取消：迟到结果丢弃（缓存也不写，保持可重试）
                                const QFileInfo fi(p);
                                const qint64 vsize = fi.size();
                                const qint64 vmtime = fi.lastModified().toMSecsSinceEpoch();
                                for (const auto &t : texts) {
                                    CardStore::instance().setOcr(p, t.first, vsize, vmtime,
                                                                 t.second);
                                    m_cardOcrTexts.insert(t.first, t.second);
                                }
                                proceedCards();
                            });
                    // 识别失败（断网/Key 错）：跳过画面文字降级为纯文字+缩略图（设计模块3）
                    connect(m_frameOcr, &FrameOcr::failed, this,
                            [this](const QString &, const QString &reason) {
                                const int rid = runningIdIfOp(TaskOp::Cards);
                                if (rid < 0)
                                    return;
                                Logger::instance().warn(
                                    QStringLiteral("画面文字识别失败，跳过 OCR 继续生成：%1")
                                        .arg(reason));
                                proceedCards();
                            });
                }
                if (!m_frameOcr->available()) {
                    // 无 Key：跳过画面文字（纯文字+缩略图），卡生成阶段再统一引导配 Key
                    Logger::instance().info(QStringLiteral("未配 Key，知识卡片跳过画面文字识别"));
                    proceedCards();
                    return;
                }
                setStatus(id, TaskState::Running, QStringLiteral("识别画面文字…"));
                m_frameOcr->startAsync(path, toRun);
            },
            Qt::QueuedConnection);
    });
}

// 卡片管线收尾：把帧（缩略图）与 OCR 文本组装成便签，启动云端分段生成
void TaskManager::proceedCards()
{
    const int id = m_runningId;
    const int idx = id >= 0 ? taskIndex(id) : -1;
    if (idx < 0 || m_tasks.at(idx).op != TaskOp::Cards)
        return; // 已被取消/收尾
    const QString path = m_tasks.at(idx).path;
    QVector<CardFrameNote> notes;
    notes.reserve(m_cardFrames.size());
    for (const auto &f : m_cardFrames)
        notes.append({f.first, f.second, m_cardOcrTexts.value(f.first)});
    m_cardGen->generateAsync(path, m_cardSegments, notes);
}

// ---- 关键画面挑选（视觉模型从断点候选帧里选复习要点）----

void TaskManager::beginKeyframes(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (AppSettings::llmApiKey().isEmpty()) {
        finishTask(id, false, QStringLiteral("未配置在线 API Key，无法挑选关键画面"));
        return;
    }
    ClipStore::instance().loadClips(path);
    QVector<Clip> frameClips;
    for (const Clip &c : ClipStore::instance().clips(path))
        if (c.isFrameSource())
            frameClips.append(c);
    const QString ff = MediaUtils::findFfmpeg();
    if (frameClips.isEmpty()) {
        finishTask(id, false,
                   QStringLiteral("没有可用标签画面来源：先手动添加标签（工具栏「添加标签」或 B 键）或跑一次「AI 自动标签」"));
        return;
    }
    if (ff.isEmpty()) {
        finishTask(id, false, QStringLiteral("未找到 ffmpeg，无法截取画面"));
        return;
    }
    setStatus(id, TaskState::Running, QStringLiteral("正在截取断点候选画面…"));

    // 候选帧：工作线程抓（断点 ≤8 张均取样，720 宽喂视觉模型），存 %TEMP%（临时用；
    // 选中的帧由完成回调拷入 thumbDirFor 持久化）
    const QString dir = QDir::temp().filePath(
        QStringLiteral("ssv_kf_%1")
            .arg(QString::fromLatin1(
                QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Md5).toHex().left(12))));
    QtConcurrent::run([this, id, path, ff, frameClips, dir]() {
        const QVector<QPair<qint64, QString>> candidates =
            FrameGrabber::grabFrames(ff, path, frameClips, 8, 720, dir);
        QMetaObject::invokeMethod(
            this,
            [this, id, path, candidates]() {
                if (m_runningId != id)
                    return; // 已被取消/收尾：迟到结果丢弃
                if (candidates.isEmpty()) {
                    finishTask(id, false, QStringLiteral("候选画面截取失败（ffmpeg/视频不可读）"));
                    return;
                }
                if (!m_keyframePicker) {
                    m_keyframePicker = new KeyframePicker(this);
                    connect(m_keyframePicker, &KeyframePicker::stateChanged, this,
                            [this](const QString &info) {
                                setStatus(runningIdIfOp(TaskOp::Keyframes), TaskState::Running,
                                          info);
                            });
                    connect(m_keyframePicker, &KeyframePicker::finished, this,
                            [this](const QString &p, const QVector<KeyframePick> &picks) {
                                const int rid = runningIdIfOp(TaskOp::Keyframes);
                                if (rid < 0)
                                    return;
                                // 选中帧拷入持久缩略图目录 + 写 doc_assets（知识文档自动刷新）
                                const QString srcDir = QDir::tempPath();
                                const QString dstDir = FrameGrabber::thumbDirFor(p);
                                QDir().mkpath(dstDir);
                                // 先清旧批次：Keyframes 可重跑（失败重试/清空已完成后再跑），
                                // 固定名 keyframe_N.jpg 在 QFile::copy 下不覆盖已存在目标——
                                // 不清旧文件重跑必"拷贝失败"或部分成功导致画面集缩水错位
                                for (const QFileInfo &old :
                                     QDir(dstDir).entryInfoList({QStringLiteral("keyframe_*.jpg")},
                                                                QDir::Files))
                                    QFile::remove(old.absoluteFilePath());
                                QVector<KeyframeItem> items;
                                int n = 0;
                                for (const KeyframePick &pick : picks) {
                                    if (pick.candidateIndex < 0
                                        || pick.candidateIndex >= m_kfCandidates.size())
                                        continue;
                                    const auto &cand = m_kfCandidates.at(pick.candidateIndex);
                                    const QString name =
                                        QStringLiteral("keyframe_%1.jpg").arg(n++);
                                    if (QFile::copy(cand.second, QDir(dstDir).filePath(name))) {
                                        KeyframeItem k;
                                        k.ms = cand.first;
                                        k.caption = pick.reason;
                                        k.thumb = name;
                                        items.append(k);
                                    }
                                }
                                m_kfCandidates.clear();
                                if (items.isEmpty()) {
                                    finishTask(rid, false,
                                               QStringLiteral("选中帧拷贝失败"));
                                    return;
                                }
                                DocAssetStore::instance().setKeyframes(p, items);
                                finishTask(rid, true,
                                           QStringLiteral("已挑选 %1 张关键画面，知识文档已更新")
                                               .arg(items.size()));
                            });
                    connect(m_keyframePicker, &KeyframePicker::failed, this,
                            [this](const QString &p, const QString &reason) {
                                Q_UNUSED(p);
                                const int rid = runningIdIfOp(TaskOp::Keyframes);
                                if (rid >= 0)
                                    finishTask(rid, false, reason);
                            });
                }
                m_kfCandidates = candidates;
                m_keyframePicker->pickAsync(path, candidates);
            },
            Qt::QueuedConnection);
    });
}

// ---- 自测题生成（云端按整片字幕+卡片标题出问答）----

void TaskManager::beginQuiz(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (AppSettings::llmApiKey().isEmpty()) {
        finishTask(id, false, QStringLiteral("未配置在线 API Key，无法生成自测题"));
        return;
    }
    if (!m_quizGen) {
        m_quizGen = new QuizGenerator(this);
        connect(m_quizGen, &QuizGenerator::stateChanged, this, [this](const QString &info) {
            setStatus(runningIdIfOp(TaskOp::Quiz), TaskState::Running, info);
        });
        connect(m_quizGen, &QuizGenerator::finished, this,
                [this](const QString &p, const QVector<QuizItem> &items) {
                    const int rid = runningIdIfOp(TaskOp::Quiz);
                    if (rid < 0)
                        return; // 已被取消/收尾：迟到信号忽略
                    DocAssetStore::instance().setQuiz(p, items);
                    finishTask(rid, true,
                               QStringLiteral("已生成 %1 道自测题，知识文档已更新")
                                   .arg(items.size()));
                });
        connect(m_quizGen, &QuizGenerator::failed, this,
                [this](const QString &p, const QString &reason) {
                    Q_UNUSED(p);
                    const int rid = runningIdIfOp(TaskOp::Quiz);
                    if (rid >= 0)
                        finishTask(rid, false, reason);
                });
    }
    // 出题材料：整片字幕 + 卡片标题（侧重参考；arg 可带题数）
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    QStringList titles;
    for (const KnowledgeCard &c : CardStore::instance().cardsFor(path))
        if (c.type != KnowledgeCard::Overview && !c.title.trimmed().isEmpty())
            titles << c.title.trimmed();
    bool okCount = false;
    int count = item.arg.toInt(&okCount);
    m_quizGen->generateAsync(path, cues, titles, okCount ? count : 8);
}

// ---- 优化字幕（AI 校对）任务 ----
// 只由用户手动入队（工具菜单 / 课程右键）；识别任务完成时不再自动追加配对任务。

void TaskManager::beginPolish(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    if (cues.isEmpty()) {
        finishTask(id, false, QStringLiteral("没有可优化的字幕"));
        return;
    }
    if (!m_polisher) {
        m_polisher = new TextPolisher(this);
        // 每块流程结束推进一次；被 stop/cancelFor 作废的块不发信号，由取消路径直接收尾
        connect(m_polisher, &TextPolisher::chunkFinished, this,
                [this](const QString &p, int changed) {
                    if (m_polishTaskId < 0 || m_polishTaskId != m_runningId)
                        return; // 已取消/已收尾/已切到别的任务：迟到信号忽略
                    m_polishChangedCount += changed;
                    runPolishNext();
                });
        connect(m_polisher, &TextPolisher::onlineDown, this, [this](const QString &) {
            if (m_polishTaskId >= 0 && m_polishTaskId == m_runningId)
                setStatus(m_runningId, TaskState::Running,
                          QStringLiteral("在线校对失败，本轮余下块保留原文…"));
        });
    }
    if (!m_polisher->available()) {
        finishTask(id, false,
                   QStringLiteral("AI 优化不可用（未配置在线 API Key，见 设置→在线 API）"));
        return;
    }
    // 整片分块（30 条/块，与实时校对口径一致），逐块串行执行
    constexpr int kChunk = 30;
    m_polishQueue.clear();
    for (int i = 0; i < cues.size(); i += kChunk)
        m_polishQueue.append(cues.mid(i, kChunk));
    m_polishTaskId = id;
    m_polishCueCount = cues.size();
    m_polishBlockDone = 0;
    m_polishBlockTotal = m_polishQueue.size();
    m_polishChangedCount = 0;
    runPolishNext(); // 状态文案由 runPolishNext 按块刷新
}

void TaskManager::runPolishNext()
{
    if (m_polishQueue.isEmpty()) {
        const int id = m_polishTaskId;
        m_polishTaskId = -1;
        // 如实汇报：修正 0 条 = 全片本就干净，不再假装“已优化”
        finishTask(id, true,
                   m_polishChangedCount > 0
                       ? QStringLiteral("已优化 %1 条字幕（修正 %2 条）")
                             .arg(m_polishCueCount)
                             .arg(m_polishChangedCount)
                       : QStringLiteral("已校对 %1 条字幕，未发现需要修正的内容")
                             .arg(m_polishCueCount));
        return;
    }
    const QVector<Subtitle::Cue> chunk = m_polishQueue.takeFirst();
    ++m_polishBlockDone;
    if (m_runningId >= 0) {
        const int idx = taskIndex(m_runningId);
        if (idx >= 0 && m_tasks.at(idx).op == TaskOp::Polish)
            setStatus(m_runningId, TaskState::Running,
                      QStringLiteral("AI 优化字幕(块 %1/%2)…")
                          .arg(m_polishBlockDone)
                          .arg(m_polishBlockTotal));
    }
    const int pid = m_polishTaskId;
    const int pidx = pid >= 0 ? taskIndex(pid) : -1;
    if (pidx >= 0)
        m_polisher->polishAsync(m_tasks.at(pidx).path, chunk);
}

// ---- 整篇翻译（P1，2026-11-16）：已解析文献逐页云端翻译 ----
// 流程：术语表阶段（首页 6000 字 → LLM 产 {"en":"zh"} JSON 持久化 paper_glossary，
// 已有则直接复用）→ 逐页翻译（提示词带术语表强制跨页一致）→ 逐页追加对照正文
// → 完成入知识库（type=paper_translate_whole）。页间检查取消标志；页数 ≤80 封顶
//（免费模型长任务边界，与扫描页 OCR 上限同口径）
void TaskManager::beginPaperTranslateWhole(const TaskItem &item)
{
    const int id = item.id;
    const QString pdf = item.arg.isEmpty() ? item.path : item.arg;
    if (!QFileInfo::exists(pdf)) {
        finishTask(id, false, QStringLiteral("PDF 文件不存在（可能已被移动/删除）"));
        return;
    }
    if (!PdfDocStore::instance().hasFreshParse(pdf)) {
        finishTask(id, false, QStringLiteral("请先解析该文献（右键 → 重新解析），再整篇翻译"));
        return;
    }
    if (!SubtitleTranslator::available()) {
        finishTask(id, false,
                   QStringLiteral("整篇翻译不可用（未配置在线 API Key，见 设置→在线 API）"));
        return;
    }
    QVector<PdfPageText> pages;
    for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdf))
        if (!p.text.trimmed().isEmpty())
            pages.append(p);
    if (pages.isEmpty()) {
        finishTask(id, false, QStringLiteral("该文献没有可翻译的文本（纯扫描件请先视觉 OCR）"));
        return;
    }
    if (pages.size() > 80) {
        finishTask(id, false,
                   QStringLiteral("有文字页 %1 页超出整篇翻译上限 80 页").arg(pages.size()));
        return;
    }
    m_ptwTaskId = id;
    m_ptwPath = pdf;
    m_ptwPages = pages;
    m_ptwIndex = 0;
    m_ptwBody.clear();
    m_ptwCancelled = false;
    ptwNext();
}

void TaskManager::ptwNext()
{
    if (m_ptwCancelled) {
        const int id = m_ptwTaskId;
        m_ptwTaskId = -1;
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    }
    const QString pdf = m_ptwPath;
    const QString name = QFileInfo(pdf).completeBaseName();
    setStatus(m_ptwTaskId, TaskState::Running,
              m_ptwIndex == 0 ? QStringLiteral("生成术语表…")
                              : QStringLiteral("翻译第 %1/%2 页…")
                                    .arg(m_ptwIndex)
                                    .arg(m_ptwPages.size()));
    QPointer<TaskManager> guard(this);
    const int gen = m_ptwGen;

    if (m_ptwIndex == 0) {
        // ---- 术语表阶段（已有则跳过）----
        const QString existing = HistoryStore::instance().paperGlossaryFor(pdf);
        if (!existing.isEmpty() && existing != QStringLiteral("{}")) {
            m_ptwIndex = 1;
            ptwNext();
            return;
        }
        const QString material = m_ptwPages.first().text.left(6000);
        const QString prompt = QStringLiteral(
            "你是学术翻译术语官。以下是论文《%1》的首页材料。请提取全文翻译时必须保持"
            "一致的 15~30 个关键术语（专业名词/模型名/算法名），只输出一个 JSON 对象："
            "{\"term\":\"定译中文\", …}（键=英文原词，值=定译中文；不要其它文字）。\n\n%2")
            .arg(name, material);
        LlmUtils::ChatParams p;
        p.maxNewTokens = 1024;
        p.temperature = 0.1;
        m_ptwReply = LlmUtils::postChat(
            prompt, p,
            [this, guard, gen, pdf](const QString &out) {
                if (!guard || gen != m_ptwGen)
                    return;
                m_ptwReply = nullptr;
                const int b = out.indexOf(QLatin1Char('{'));
                const int e = out.lastIndexOf(QLatin1Char('}'));
                const QJsonDocument gloss =
                    QJsonDocument::fromJson(out.mid(b, e - b + 1).toUtf8());
                HistoryStore::instance().setPaperGlossary(
                    pdf, gloss.isObject()
                             ? QString::fromUtf8(gloss.toJson(QJsonDocument::Compact))
                             : QStringLiteral("{}"));
                m_ptwIndex = 1;
                ptwNext();
            },
            [this, guard, gen](const QString &err) {
                if (!guard || gen != m_ptwGen)
                    return;
                m_ptwReply = nullptr;
                const int id = m_ptwTaskId;
                m_ptwTaskId = -1;
                finishTask(id, false, QStringLiteral("术语表生成失败：%1").arg(err));
            });
        return;
    }

    // ---- 逐页翻译阶段 ----
    const int idx = m_ptwIndex - 1; // 0-based 页
    if (idx >= m_ptwPages.size()) {
        // 收尾：对照文档入知识库
        const QString title = QStringLiteral("《%1》· 整篇翻译").arg(name).left(80);
        const int docId = DocumentStore::instance().upsertDocument(
            title, QStringLiteral("paper_translate_whole"), pdf, m_ptwBody,
            QStringLiteral("{}"));
        const int id = m_ptwTaskId;
        m_ptwTaskId = -1;
        if (docId > 0)
            finishTask(id, true,
                       QStringLiteral("整篇翻译完成：%1 页对照文档已入知识库")
                           .arg(m_ptwPages.size()));
        else
            finishTask(id, false, QStringLiteral("翻译完成但文档写入知识库失败"));
        return;
    }
    const PdfPageText &pg = m_ptwPages.at(idx);
    const QString gloss = HistoryStore::instance().paperGlossaryFor(pdf);
    QString glossBlock;
    if (gloss != QStringLiteral("{}")) {
        // 术语表展开成行（跨页一致性的关键注入）
        const QJsonDocument gd = QJsonDocument::fromJson(gloss.toUtf8());
        QStringList pairs;
        if (gd.isObject()) {
            for (auto it = gd.object().constBegin(); it != gd.object().constEnd(); ++it)
                pairs << QStringLiteral("%1=%2").arg(it.key(), it.value().toString());
        }
        if (!pairs.isEmpty())
            glossBlock = QStringLiteral("术语表（必须按此定译，不得另译）：\n%1\n")
                             .arg(pairs.join(QStringLiteral("；")));
    }
    const QString prompt = QStringLiteral(
        "你是学术翻译。把下面这页论文文本翻译成中文：\n"
        "1. 逐段输出：每个英文原文段落后紧跟其中文翻译段落（译文以「译文：」开头）；\n"
        "2. 专业术语首次出现时括号保留英文原词；公式、引用标记 [N]、变量名原样保留；\n"
        "3. 不增译、不漏段、不总结；只输出译文内容，不要解释。\n%1\n%2")
        .arg(glossBlock, pg.text.left(8000));
    LlmUtils::ChatParams p;
    p.maxNewTokens = 2048;
    p.temperature = 0.2;
    m_ptwReply = LlmUtils::postChat(
        prompt, p,
        [this, guard, gen, idx, pg](const QString &full) {
            if (!guard || gen != m_ptwGen)
                return;
            m_ptwReply = nullptr;
            if (m_ptwCancelled) {
                ptwNext();
                return;
            }
            m_ptwBody += QStringLiteral("## 第 %1 页\n\n%2\n\n").arg(pg.page).arg(full);
            ++m_ptwIndex;
            ptwNext();
        },
        [this, guard, gen, idx](const QString &err) {
            if (!guard || gen != m_ptwGen)
                return;
            m_ptwReply = nullptr;
            const int id = m_ptwTaskId;
            m_ptwTaskId = -1;
            finishTask(id, false,
                       QStringLiteral("第 %1 页翻译失败：%2（此前页已产出，重跑将从术语表续起）")
                           .arg(idx + 1)
                           .arg(err));
        });
}

// ---- 翻译字幕（双语，2026-11-13 自子项目移植）----
// 读整片已识别字幕交 SubtitleTranslator 云端分块翻译（档位感知：免费 45 条/块+2 并发 /
// 收费 90+6），译文按条写回 SubtitleStore（Cue.translation），完成后由主窗口固化成稿。
// 目标语言取 设置→通用；内容已是目标语言则短路完成（输出单语）。
void TaskManager::beginTranslate(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    if (cues.isEmpty()) {
        finishTask(id, false, QStringLiteral("没有可翻译的字幕（先识别字幕）"));
        return;
    }
    if (!SubtitleTranslator::available()) {
        finishTask(id, false,
                   QStringLiteral("翻译不可用（未配置在线 API Key，见 设置→在线 API）"));
        return;
    }
    const QString target = AppSettings::translateTargetLang();
    const QString src = SubtitleTranslator::guessSourceLang(cues);
    if (!src.isEmpty() && src == target) {
        // 内容已是目标语言：诚实短路而非假装翻译一遍
        finishTask(id, true, QStringLiteral("内容已是%1，无需翻译（保持单语）")
                                  .arg(SubtitleTranslator::targetLangName(target)));
        return;
    }
    if (!m_translator) {
        m_translator = new SubtitleTranslator(this);
        // 回调一律过双守卫（在跑且是本任务）：取消/清队后的迟到信号不得写库
        connect(m_translator, &SubtitleTranslator::chunkProgress, this,
                [this](const QString &, int done, int total) {
                    if (m_translateTaskId >= 0 && m_translateTaskId == m_runningId)
                        setStatus(m_runningId, TaskState::Running,
                                  QStringLiteral("翻译字幕（块 %1/%2）…").arg(done).arg(total));
                });
        connect(m_translator, &SubtitleTranslator::chunkFailed, this,
                [this](const QString &, int start, int count, const QString &reason) {
                    Q_UNUSED(start);
                    Q_UNUSED(reason);
                    if (m_translateTaskId >= 0 && m_translateTaskId == m_runningId)
                        m_translateFailedCues += count; // 该段保留原声单语，完成文案如实汇报
                });
        connect(m_translator, &SubtitleTranslator::finished, this,
                [this](const QString &p, const QVector<QString> &translations,
                       int translatedCount) {
                    Q_UNUSED(translatedCount);
                    if (m_translateTaskId < 0 || m_translateTaskId != m_runningId)
                        return; // 已取消：stop 已作废在途，迟到的 finished 直接丢弃
                    const int id = m_translateTaskId;
                    m_translateTaskId = -1;
                    // 译文写回（2026-11-15 数据传输审计修错位）：翻译耗时数分钟，期间用户
                    // 增删行/实时校对/识别补洞会改变行序——按下标写必错行（同 TextPolisher
                    // 守卫思路）。改为按快照行的 (start,text) 在当前 store 里匹配落位：
                    // 同一行才写、被改动/删除的行跳过；applied==0 不写回（无变化不刷 UI）
                    SubtitleStore &store = SubtitleStore::instance();
                    const QVector<Subtitle::Cue> snap = m_translateSnapshot;
                    QVector<Subtitle::Cue> cues = store.cues(p);
                    int applied = 0;
                    for (int i = 0; i < snap.size() && i < translations.size(); ++i) {
                        const QString tr = translations.at(i).trimmed();
                        if (tr.isEmpty())
                            continue;
                        for (Subtitle::Cue &c : cues) {
                            if (c.start == snap.at(i).start && c.text == snap.at(i).text) {
                                c.translation = tr;
                                ++applied;
                                break;
                            }
                        }
                    }
                    if (applied > 0)
                        store.setCues(p, cues); // cuesChanged → 画面/编辑器即时刷新
                    const bool ok = applied > 0;
                    finishTask(id, ok,
                               ok ? QStringLiteral("双语字幕就绪：%1/%2 条译文%3")
                                       .arg(applied)
                                       .arg(snap.size())
                                       .arg(m_translateFailedCues > 0
                                                ? QStringLiteral("（%1 条翻译失败保留单语）")
                                                      .arg(m_translateFailedCues)
                                                : QString())
                                  : QStringLiteral("翻译失败：未获得任何译文（检查网络/API Key）"));
                    m_translateFailedCues = 0;
                    m_translateSnapshot.clear();
                });
    }
    m_translateTaskId = id;
    m_translateFailedCues = 0;
    m_translateSnapshot = cues; // 快照：翻译期间可能被并发改序，收尾按 (start,text) 匹配
    setStatus(id, TaskState::Running, QStringLiteral("翻译字幕…"));
    m_translator->translateAsync(path, cues, target);
}

// ---- 单任务取消：杀进度 ----

void TaskManager::cancelTask(int id)
{
    const int idx = taskIndex(id);
    if (idx < 0)
        return;
    const TaskItem item = m_tasks.at(idx);
    if (item.live) {
        // live 优化字幕可中止：行置已取消 + 请求协调器停 TextPolisher（块计数
        // 由 cancelPolishFor 一并清理，此后该视频可重新起跑校对）；其余监视行
        //（实时字幕）仍走 removeTasks（主窗口负责停实时识别）
        if (item.op == TaskOp::Polish) {
            setStatus(id, TaskState::Cancelled, QStringLiteral("已取消"));
            emit livePolishCancelRequested(item.path);
        }
        return;
    }

    if (item.state != TaskState::Running) {
        removeTasks({id}); // 排队中的任务：直接移除
        return;
    }

    // 正在执行：按类型杀进度
    switch (item.op) {
    case TaskOp::Subtitle:
        // 引擎在窗口间检查取消标志并停止后续窗口；run 返回后由 beginSubtitle 的
        // 收尾逻辑统一丢弃进度、清配对优化任务并 finishCancelled
        m_subCancelRequested.store(true); // 引擎入口会重置自身标志，故另记一份
        if (m_subEngine)
            m_subEngine->requestCancel();
        setStatus(id, TaskState::Running, QStringLiteral("正在终止识别…"));
        return;
    case TaskOp::Summary:
        if (m_summaryGen)
            m_summaryGen->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Translate:
        // stop 作废在途请求与排队块，finished 不再发；已写库的部分译文丢弃（未写）
        if (m_translator)
            m_translator->stop();
        m_translateTaskId = -1;
        m_translateFailedCues = 0;
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::PaperTranslateWhole:
        // 页间取消：置标志 + 作废在途页请求（ptwNext 回调代次校验后不再推进）
        m_ptwCancelled = true;
        if (m_ptwReply) {
            LlmUtils::cancelReply(m_ptwReply);
            m_ptwReply = nullptr;
        }
        ++m_ptwGen;
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::AiClip:
        if (m_clipFinder)
            m_clipFinder->stop();
        m_clipAiStage = ClipAiStage::Idle;
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Clip:
        // 本地检测是秒级的纯计算，但配了 Key 时会等云端给断点起名——那一步要能中止
        if (m_clipAiStage == ClipAiStage::LabelLocal) {
            if (m_clipFinder)
                m_clipFinder->stop();
            m_clipAiStage = ClipAiStage::Idle;
            m_pendingLocalClips.clear();
            finishCancelled(id, QStringLiteral("用户取消"));
            return;
        }
        setStatus(id, TaskState::Running, QStringLiteral("本地检测即将结束，无法中途取消"));
        return;
    case TaskOp::Knowledge:
        if (m_knowledgeExtractor)
            m_knowledgeExtractor->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::MindMap:
        if (m_mindMapGen)
            m_mindMapGen->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Keyframes:
        if (m_keyframePicker)
            m_keyframePicker->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Quiz:
        if (m_quizGen)
            m_quizGen->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Cards:
        if (m_cardGen)
            m_cardGen->stop();
        if (m_frameOcr)
            m_frameOcr->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Polish:
        m_polishTaskId = -1;
        m_polishQueue.clear();
        if (m_polisher)
            m_polisher->cancelFor(item.path); // 在跑的校对请求作废、排队块丢弃
        finishCancelled(id, QStringLiteral("用户取消，已丢弃优化进度"));
        return;
    case TaskOp::Denoise:
        if (m_denoiseProc) {
            m_denoiseProc->kill();
            m_denoiseProc->deleteLater();
            m_denoiseProc = nullptr; // 迟到的 finished 信号由指针守卫丢弃
        }
        QFile::remove(DenoisePreset::denoisedCachePath(item.path)
                      + QStringLiteral(".part"));
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::ParsePdf:
        // 代次作废即停：解析结果整份替换入库发生在最后一步，中途取消不落库
        if (m_pdfParser)
            m_pdfParser->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Remaster:
        // 管线的 cancel 只置原子标志：工作线程在轮询间隙自行杀进程、清 .part，
        // finished(已取消) 回调里 finishCancelled（不跨线程碰 QProcess）
        if (m_remasterPipe)
            m_remasterPipe->cancel();
        return;
    }
}

// ---- 解析讲义/论文 PDF（文本层 + 扫描页视觉 OCR 兜底 → pdf_docs → 自动对齐）----

void TaskManager::beginParsePdf(const TaskItem &item)
{
    const int id = item.id;
    // 双层架构：path=arg=PDF 绝对路径 → 全局文献解析（文献层入口，无视频绑定）；
    // path=视频路径 + arg=PDF → 讲义模式（解析+对齐+课程守卫，与之前一致）
    const bool global = item.path == item.arg;
    const QString videoPath = global ? QString() : item.path;
    const QString pdfPath = item.arg;
    if (pdfPath.isEmpty() || !QFileInfo::exists(pdfPath)) {
        finishTask(id, false, QStringLiteral("PDF 文件不存在（可能已被移动/删除）"));
        return;
    }
    if (!PdfParser::available()) {
        finishTask(id, false,
                   QStringLiteral("未安装 Qt PDF 组件：请在 Qt MaintenanceTool → Additional "
                                  "Libraries 勾选「Qt PDF」后重新编译"));
        return;
    }
    // 幂等命中：PDF 未变（size/mtime 一致）且已有行框几何，秒完成；顺手补跑对齐
    //（此前可能因无帧文字跳过，现在材料齐了）。全局模式无对齐。
    // 解析新鲜但缺行框（本功能上线前的存量解析）→ 落到完整解析重跑，顺带补齐 page_blocks
    if (PdfDocStore::instance().hasFreshParse(pdfPath)
        && PdfDocStore::instance().hasBlocks(pdfPath)) {
        if (!global && !PdfDocStore::instance().hasAlign(videoPath, pdfPath))
            runPdfAlignNow(videoPath, pdfPath);
        finishTask(id, true, QStringLiteral("已有解析结果，直接可用"));
        return;
    }
    if (!m_pdfParser) {
        m_pdfParser = new PdfParser(this);
        // 回调一律过双守卫（运行中且是本任务）：取消/清队后的迟到结果不得落库
        connect(m_pdfParser, &PdfParser::stateChanged, this, [this](const QString &info) {
            const int rid = runningIdIfOp(TaskOp::ParsePdf);
            if (rid >= 0)
                setStatus(rid, TaskState::Running, info);
        });
        connect(m_pdfParser, &PdfParser::finished, this,
                [this](const QString &pdfPath, const QVector<PdfPageText> &pages,
                       const QVector<PdfBox> &boxes) {
                    const int rid = runningIdIfOp(TaskOp::ParsePdf);
                    if (rid < 0 || rid != m_pdfTaskId || pdfPath != m_pdfPath)
                        return;
                    // 课程守卫（仅讲义模式）：解析期间关联视频全被移除 → 不写库
                    //（防"复活"），如实收尾。全局模式无视频绑定，直接落库
                    if (!m_pdfGlobal && PdfDocStore::instance().videosForPdf(pdfPath).isEmpty()) {
                        finishTask(rid, true, QStringLiteral("关联视频已移除，丢弃解析结果"));
                        return;
                    }
                    const QFileInfo fi(pdfPath);
                    if (!PdfDocStore::instance().replacePages(
                            pdfPath, fi.size(), fi.lastModified().toMSecsSinceEpoch(), pages)) {
                        finishTask(rid, false, QStringLiteral("解析结果写入数据库失败"));
                        return;
                    }
                    // 行框几何落库（page_blocks）。失败不致命：页文本已完整可用，
                    // 且 hasBlocks 门控会让下次解析自动重跑补齐（自愈）
                    if (!PdfDocStore::instance().replacePageBlocks(
                            pdfPath, fi.size(), fi.lastModified().toMSecsSinceEpoch(), boxes))
                        Logger::instance().warn(
                            QStringLiteral("PDF %1：行框几何写入失败（文本已入库，下次解析自动补齐）")
                                .arg(QFileInfo(pdfPath).fileName()));
                    int nonEmpty = 0;
                    for (const PdfPageText &p : pages)
                        if (!p.text.trimmed().isEmpty())
                            ++nonEmpty;
                    // 对齐紧跟解析（帧 OCR 缓存为空时 runPdfAlignNow 内部自行跳过）；
                    // 全局模式无视频绑定，跳过对齐
                    if (!m_pdfGlobal)
                        runPdfAlignNow(m_pdfVideoPath, pdfPath);
                    finishTask(rid, true,
                               QStringLiteral("解析完成：%1 页（%2 页有文字，行框 %3）")
                                   .arg(pages.size())
                                   .arg(nonEmpty)
                                   .arg(boxes.size()));
                });
        connect(m_pdfParser, &PdfParser::failed, this,
                [this](const QString &pdfPath, const QString &reason) {
                    const int rid = runningIdIfOp(TaskOp::ParsePdf);
                    if (rid < 0 || rid != m_pdfTaskId || pdfPath != m_pdfPath)
                        return;
                    finishTask(rid, false, reason);
                });
    }
    if (m_pdfParser->busy()) { // 不应发生（队列串行），防御性处理
        finishTask(id, false, QStringLiteral("已有 PDF 解析在跑"));
        return;
    }
    setStatus(id, TaskState::Running, QStringLiteral("准备解析…"));
    m_pdfTaskId = id;
    m_pdfVideoPath = videoPath;
    m_pdfPath = pdfPath;
    m_pdfGlobal = global;
    m_pdfParser->startAsync(pdfPath);
}

// 时刻↔页码对齐：断点帧的画面 OCR 文字（板书/幻灯片）× PDF 各页文本词面匹配，
// 连续同页合并成区间入 pdf_align。没有帧文字（未跑过卡片管线/无断点）时跳过并说明。
void TaskManager::runPdfAlignNow(const QString &videoPath, const QString &pdfPath)
{
    const QFileInfo vi(videoPath);
    if (!vi.exists())
        return;
    QVector<QPair<int, QString>> pages;
    for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdfPath))
        pages.append({ p.page, p.text });
    if (pages.isEmpty())
        return;
    const auto index = PdfAlign::buildIndex(pages);

    // 对齐两路输入（互补，都命中才算数）：
    //   ① 帧画面 OCR 文字（板书/幻灯片——需先跑过卡片管线才有缓存）
    //   ② 字幕文本（反思第一轮加入：讲义型视频老师照讲义念，字幕与页文本高度同源，
    //      不依赖任何前置管线——覆盖率的主力路；短句命中词种 ≥2 的门槛与帧一致）
    const auto frames = CardStore::instance().ocrListFor(
        videoPath, vi.size(), vi.lastModified().toMSecsSinceEpoch());
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(videoPath);
    if (frames.isEmpty() && cues.isEmpty()) {
        Logger::instance().info(
            QStringLiteral("讲义对齐跳过（无帧画面文字也无字幕，可先识别字幕或执行「生成知识卡片」）：%1")
                .arg(QFileInfo(pdfPath).fileName()));
        return;
    }
    QVector<QPair<qint64, int>> hits;
    int matchedFrames = 0;
    for (const auto &f : frames) {
        const int page = PdfAlign::matchPage(f.second, index);
        if (page > 0) {
            hits.append({ f.first, page });
            ++matchedFrames;
        }
    }
    int matchedCues = 0;
    for (const Subtitle::Cue &c : cues) {
        const int page = PdfAlign::matchPage(c.text, index);
        if (page > 0) {
            hits.append({ c.start, page });
            ++matchedCues;
        }
    }
    const auto ranges = PdfAlign::mergeRanges(hits);
    PdfDocStore::instance().replaceAlign(videoPath, pdfPath, ranges);
    Logger::instance().info(QStringLiteral("讲义对齐完成：%1 ← %2（帧 %3/%4、字幕句 %5/%6 命中，%7 个区间）")
                                .arg(QFileInfo(videoPath).fileName(),
                                     QFileInfo(pdfPath).fileName())
                                .arg(matchedFrames)
                                .arg(frames.size())
                                .arg(matchedCues)
                                .arg(cues.size())
                                .arg(ranges.size()));
}

int TaskManager::runningIdIfOp(TaskOp op) const
{
    const int rid = m_runningId;
    const int idx = rid >= 0 ? taskIndex(rid) : -1;
    if (idx < 0 || m_tasks.at(idx).op != op)
        return -1;
    return rid;
}

void TaskManager::finishCancelled(int id, const QString &message)
{
    const int idx = taskIndex(id);
    if (idx < 0)
        return;
    TaskItem &item = m_tasks[idx];
    item.state = TaskState::Cancelled;
    item.info = message;
    ++m_done;
    emit taskChanged(id);

    emit taskCompleted(id, item.path, item.op, false, message, QString());
    m_runningId = -1;
    processNext();
}

// ---- 拖拽排序 ----

void TaskManager::moveTasks(const QList<int> &ids, int targetRow)
{
    // 只允许移动“排队中”的任务（运行中/live 固定不动），保持用户拖拽的相对顺序
    QList<TaskItem> moved;
    for (int id : ids) {
        const int idx = taskIndex(id);
        if (idx < 0)
            continue;
        if (m_tasks.at(idx).state == TaskState::Queued && !m_tasks.at(idx).live)
            moved.append(m_tasks.at(idx));
    }
    if (moved.isEmpty())
        return;
    const int movedBeforeTarget = [this, &ids, targetRow]() {
        int n = 0;
        for (int r = 0; r < targetRow && r < m_tasks.size(); ++r)
            if (ids.contains(m_tasks.at(r).id))
                ++n;
        return n;
    }();
    for (const TaskItem &t : moved) {
        const int idx = taskIndex(t.id);
        if (idx >= 0)
            m_tasks.removeAt(idx);
    }
    // 插入点 = 目标行(扣除随移动前移的行数)；不得插到运行中任务之前
    int insertAt = qBound(0, targetRow - movedBeforeTarget, m_tasks.size());
    const int runningIdx = taskIndex(m_runningId);
    if (runningIdx >= 0)
        insertAt = qMax(insertAt, runningIdx + 1);
    for (int i = 0; i < moved.size(); ++i)
        m_tasks.insert(qMin(insertAt + i, m_tasks.size()), moved.at(i));
    emit tasksChanged();
    Logger::instance().info(QStringLiteral("已调整 %1 个任务的优先级").arg(moved.size()));
}

// ---- 生成降噪音频（视频流复制、仅处理音轨；产物供播放器无缝换源） ----

void TaskManager::beginDenoise(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (m_denoiseProc) { // 不应发生（队列串行），防御性收尾
        m_denoiseProc->kill();
        m_denoiseProc->deleteLater();
        m_denoiseProc = nullptr;
    }
    const QString out = DenoisePreset::denoisedCachePath(path);
    if (QFileInfo::exists(out)) {
        finishTask(id, true, QStringLiteral("已有降噪副本，直接可用"));
        return;
    }
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty()) {
        finishTask(id, false, QStringLiteral("未找到 ffmpeg，无法生成降噪音频"));
        return;
    }
    const QString part = out + QStringLiteral(".part");
    // AI 档模型缺失会在 buildDenoiseChain 内静默回退标准档（只记日志）——任务行给可见提示
    QString modeNote;
    if (DenoisePreset::currentMode() == DenoisePreset::Mode::Ai
        && DenoisePreset::locateRnnoiseModel().isEmpty())
        modeNote = QStringLiteral("（AI 模型缺失，按标准档生成）");
    setStatus(id, TaskState::Running, QStringLiteral("生成降噪音频…%1").arg(modeNote));

    auto *proc = new QProcess(this);
    m_denoiseProc = proc;
    ProcessRegistry::add(proc);
    connect(proc, &QProcess::started, proc, [proc]() {
#ifdef Q_OS_WIN
        // 降优先级：绝不与播放解码抢 CPU/磁盘
        const auto pid = proc->processId();
        if (pid != 0) {
            HANDLE h = ::OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
            if (h) {
                ::SetPriorityClass(h, BELOW_NORMAL_PRIORITY_CLASS);
                ::CloseHandle(h);
            }
        }
#endif
    });
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, proc, id, path, part, out](int code, QProcess::ExitStatus) {
                Q_UNUSED(path);
                if (m_denoiseProc != proc)
                    return; // 已被取消/替换：迟到信号忽略
                m_denoiseProc = nullptr;
                proc->deleteLater();
                if (code != 0 || !QFileInfo::exists(part)) {
                    QFile::remove(part);
                    finishTask(id, false,
                               QStringLiteral("音频降噪处理失败（检查音轨是否可解码）"));
                    return;
                }
                // 课程在生成期间被移除：丢弃产物不落盘（防已删课程的副本重新写回磁盘）
                if (m_courseContains && !m_courseContains(path)) {
                    QFile::remove(part);
                    finishTask(id, false, QStringLiteral("课程已移除，降噪副本已丢弃"));
                    return;
                }
                QFile::remove(out);
                if (!QFile::rename(part, out)) {
                    QFile::remove(part);
                    finishTask(id, false, QStringLiteral("降噪副本保存失败"));
                    return;
                }
                finishTask(id, true, QStringLiteral("已生成降噪音频"));
            });
    // 视频流逐比特复制（画面零影响），仅音轨降噪转 AAC；.part 需显式 -f matroska
    proc->start(ff, {QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-i"), path,
                     QStringLiteral("-c:v"), QStringLiteral("copy"),
                     QStringLiteral("-af"), DenoisePreset::buildDenoiseChain(),
                     QStringLiteral("-c:a"), QStringLiteral("aac"),
                     QStringLiteral("-b:a"), QStringLiteral("160k"),
                     QStringLiteral("-f"), QStringLiteral("matroska"),
                     part});
}

// ---- 生成AI画质副本（离线重制管线：真链增强/时域降噪，可选插帧/超分；产物供播放器换源） ----

void TaskManager::beginRemaster(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (m_remasterPipe) { // 不应发生（队列串行），防御性收尾
        m_remasterPipe->cancel();
        m_remasterPipe->deleteLater();
        m_remasterPipe = nullptr;
    }
    m_remasterId = id;

    // 缓存键含音轨降噪位：arg 带 "denoise"（入队时降噪开关开着）的副本与不带的分开缓存
    const QString out = Remaster::remasterCachePath(path, item.arg.contains(QLatin1String("denoise")));
    if (QFileInfo::exists(out)) {
        finishTask(id, true, QStringLiteral("已有AI画质副本，直接可用"));
        return;
    }

    Remaster::Request rq;
    rq.sourcePath = path;
    rq.outputPath = out;

    // 增强参数：手动模式用设置里的四段滑杆；智能模式由管线内自持 Agent 逐帧调参
    //（离线无实时预算，Agent 全片评估的质量只高不低）
    if (AppSettings::enhanceMode() == QStringLiteral("manual")) {
        rq.fx.vivid = { AppSettings::enhanceVividOn(), AppSettings::enhanceVividStrength() };
        rq.fx.denoise = { AppSettings::enhanceDenoiseOn(), AppSettings::enhanceDenoiseStrength() };
        rq.fx.tone = { AppSettings::enhanceToneOn(), AppSettings::enhanceToneStrength() };
        rq.fx.sharpen = { AppSettings::enhanceSharpenOn(), AppSettings::enhanceSharpenStrength() };
        rq.enhance = rq.fx.anyOn();
    } else {
        rq.enhance = true;
        rq.fxAgentDriven = true;
    }
    // 时域降噪（离线专属，默认开；设置存 0~100，管线用 0~1）
    rq.temporalDenoise = AppSettings::remasterTemporalOn();
    rq.temporalStrength = AppSettings::remasterTemporalStrength() / 100.0;
    // GPU 精降噪（nlmeans_vulkan；工具不可用时管线自动跳过）
    rq.nlmeansDenoise = AppSettings::remasterNlmeansOn();
    // AI 段
    rq.superres = AppSettings::remasterSrOn();
    rq.srModel = AppSettings::remasterSrModel();
    rq.srScale = Remaster::scaleOfModel(rq.srModel);
    rq.srTile = AppSettings::remasterSrTile();
    rq.interp = AppSettings::remasterInterpOn();
    rq.interpFps = AppSettings::remasterInterpFps();
    // 去色带/去块（编码侧软滤镜，可选）
    QStringList vf;
    if (AppSettings::remasterDeband())
        vf << QStringLiteral("deband=0.03:0.03:0.03:0.03:24");
    if (AppSettings::remasterDeblock())
        vf << QStringLiteral("deblock=filter=weak:block=4");
    rq.encodeVf = vf.join(QLatin1Char(','));
    // 音频：入队时音频降噪开着（arg 带 "denoise"）→ 副本音轨一并降噪
    if (item.arg.contains(QLatin1String("denoise")))
        rq.encodeAf = DenoisePreset::buildDenoiseChain();

    if (rq.superres && Remaster::locateRealesrgan().isEmpty()) {
        finishTask(id, false, QStringLiteral("未找到 realesrgan-ncnn-vulkan（tools/realesrgan），超分段不可用"));
        return;
    }
    if (rq.interp && Remaster::locateRife().isEmpty()) {
        finishTask(id, false, QStringLiteral("未找到 rife-ncnn-vulkan（tools/rife），插帧段不可用"));
        return;
    }
    if (!rq.enhance && !rq.superres && !rq.interp && !rq.temporalDenoise
        && rq.encodeVf.isEmpty() && rq.encodeAf.isEmpty()) {
        finishTask(id, true, QStringLiteral("未开启任何画质处理，跳过生成"));
        return;
    }

    setStatus(id, TaskState::Running, QStringLiteral("准备AI画质副本…"));
    m_remasterPipe = new Remaster::Pipeline(this);
    connect(m_remasterPipe, &Remaster::Pipeline::progress, this,
            [this, id](int pct, const QString &stage) {
                if (m_remasterId != id)
                    return; // 迟到信号守卫
                setStatus(id, TaskState::Running, QStringLiteral("%1 %2%").arg(stage).arg(pct));
            });
    connect(m_remasterPipe, &Remaster::Pipeline::finished, this,
            [this, id, path, rq](bool ok, const QString &err) {
                if (m_remasterId != id)
                    return; // 已被取消/替换：迟到回调忽略
                m_remasterPipe->deleteLater();
                m_remasterPipe = nullptr;
                m_remasterId = -1;
                // 课程在生成期间被移除：管线已把副本落位（管线内部 rename），
                // 这里立即删掉产物不留给已删课程（内存/DB 均有守卫，此处补文件面）
                if (ok && m_courseContains && !m_courseContains(path)) {
                    QFile::remove(rq.outputPath);
                    QFile::remove(rq.outputPath + QStringLiteral(".part"));
                    finishTask(id, false, QStringLiteral("课程已移除，AI画质副本已丢弃"));
                    return;
                }
                if (!ok) {
                    if (err == QStringLiteral("已取消"))
                        finishCancelled(id, QStringLiteral("用户取消"));
                    else
                        finishTask(id, false, err);
                    return;
                }
                finishTask(id, true,
                           QStringLiteral("已生成AI画质副本（开启画质增强自动换源）"));
            });
    m_remasterPipe->setRequest(rq);
    m_remasterPipe->start();
}

void TaskManager::finishTask(int id, bool ok, const QString &message,
                    const QString &resultText)
{
    const int idx = taskIndex(id);
    if (idx < 0)
        return;
    TaskItem &item = m_tasks[idx];
    item.state = ok ? TaskState::Ok : TaskState::Failed;
    item.info = message;
    ++m_done;
    emit taskChanged(id);

    emit taskCompleted(id, item.path, item.op, ok, message, resultText);
    item.resultText.clear();
    m_runningId = -1;
    processNext();
}

void TaskManager::abortRest()
{
    for (TaskItem &t : m_tasks) {
        if (t.state == TaskState::Queued) {
            t.state = TaskState::Cancelled;
            t.info = QStringLiteral("队列已取消");
        }
    }
    m_runningId = -1;
    emit tasksChanged();
    emit runningChanged(false);
    emit queueFinished(true);
    Logger::instance().warn(QStringLiteral("批量任务已取消，剩余任务跳过"));
}

void TaskManager::setStatus(int id, TaskState state, const QString &info)
{
    const int idx = taskIndex(id);
    if (idx < 0)
        return;
    TaskItem &t = m_tasks[idx];
    if (t.state == state && t.info == info)
        return; // 未变化不刷信号，避免死循环
    t.state = state;
    t.info = info;
    emit taskChanged(id);
}

void TaskManager::setRunningItem(int id)
{
    m_runningId = id;
    emit runningChanged(true);
}

qint64 TaskManager::fetchDurationMs(const QString &path)
{
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty())
        return 0;
    QProcess proc;
    proc.start(ff, {QStringLiteral("-hide_banner"), QStringLiteral("-i"), path});
    if (!proc.waitForFinished(10000))
        return 0;
    const QString err = QString::fromLocal8Bit(proc.readAllStandardError());
    // ffmpeg -i 无输出参数时会打印媒体信息到 stderr 后退出，含 Duration: hh:mm:ss.xx
    const QRegularExpression re(QStringLiteral("Duration:\\s*(\\d+):(\\d+):(\\d+(?:\\.\\d+)?)"));
    const QRegularExpressionMatch m = re.match(err);
    if (!m.hasMatch())
        return 0;
    return m.captured(1).toLongLong() * 3600000
           + m.captured(2).toLongLong() * 60000
           + static_cast<qint64>(m.captured(3).toDouble() * 1000.0);
}
