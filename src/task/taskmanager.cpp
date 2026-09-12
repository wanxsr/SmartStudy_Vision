#include "taskmanager.h"

#include "aiclipdetector.h"
#include "clipdetector.h"
#include "clipstore.h"
#include "denoisepreset.h"
#include "cliplabeler.h"
#include "llmutils.h"
#include "logger.h"
#include "processregistry.h"
#include "settingsdialog.h"
#include "silencedetector.h"
#include "subtitlestore.h"
#include "summarygenerator.h"
#include "textpolisher.h"
#include "whisperengine.h"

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

// 用户自设断点抓帧：每断点取 start+0.5s 一帧（缩放至 720 宽，JPEG）；
// 断点多于 8 个时按时间均匀取样。返回 {断点时间ms, 帧图路径}，失败的帧跳过。
QVector<QPair<qint64, QString>> captureBreakpointFrames(const QString &ff,
                                                        const QString &video,
                                                        const QVector<Clip> &clips)
{
    QVector<QPair<qint64, QString>> frames;
    if (clips.isEmpty() || ff.isEmpty())
        return frames;

    QVector<Clip> sorted = clips;
    std::sort(sorted.begin(), sorted.end(),
              [](const Clip &a, const Clip &b) { return a.start < b.start; });
    QVector<int> pickIdx;
    const int total = sorted.size();
    if (total <= 8) {
        for (int i = 0; i < total; ++i)
            pickIdx << i;
    } else {
        for (int k = 0; k < 8; ++k) // 均匀取样，覆盖首尾
            pickIdx << qRound(k * double(total - 1) / 7.0);
    }

    const QString dirName = QString::fromUtf8(
        QCryptographicHash::hash(video.toUtf8(), QCryptographicHash::Md5).toHex().left(12));
    const QString dir = QDir::temp().filePath(QStringLiteral("ssv_sum_frames_%1").arg(dirName));
    QDir().mkpath(dir);

    int n = 0;
    for (int idx : pickIdx) {
        const qint64 atMs = qMax<qint64>(0, sorted.at(idx).start + 500);
        const QString jpg = QDir(dir).filePath(QStringLiteral("frame_%1.jpg").arg(n));
        QProcess p;
        p.start(ff, {QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-ss"), QString::number(atMs / 1000.0, 'f', 3),
                     QStringLiteral("-i"), video,
                     QStringLiteral("-frames:v"), QStringLiteral("1"),
                     QStringLiteral("-vf"), QStringLiteral("scale=720:-2"),
                     QStringLiteral("-q:v"), QStringLiteral("4"),
                     jpg});
        if (p.waitForFinished(20000) && p.exitCode() == 0 && QFileInfo::exists(jpg))
            frames.append({sorted.at(idx).start, jpg});
        ++n;
    }
    return frames;
}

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
        if (!t.live && (t.state == TaskState::queued() || t.state == TaskState::running()))
            ++n;
    return n;
}

int TaskManager::liveTaskId(const QString &path) const
{
    for (const TaskItem &t : m_tasks)
        if (t.live && t.path == path)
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

void TaskManager::addTasks(const QStringList &paths, TaskOp op, const QString &arg)
{
    int added = 0;
    int skipped = 0;
    const QString queued = TaskState::queued();
    const QString running = TaskState::running();
    for (const QString &p : paths) {
        if (p.isEmpty())
            continue;
        // 去重：同一(路径+操作)若已在排队/执行中，或已经成功过(含已完成行)，都不再重复加入，
        // 避免重复占用 CPU；仅“失败/取消”允许重试（清空已完成后可再生成）。
        // 例外：内容总结（子幕可能被 LLM 校对等继续修正）只防重复排队/执行，已完成可再点重跑。
        bool pending = false;
        for (const TaskItem &t : m_tasks) {
            const bool finishedOk = (op != TaskOp::Summary && t.state == TaskState::ok());
            if (t.path == p && t.op == op
                && (t.state == queued || t.state == running || finishedOk)) {
                pending = true;
                break;
            }
        }
        if (pending) {
            ++skipped;
            continue;
        }
        TaskItem item;
        item.id = m_nextId++;
        item.path = p;
        item.op = op;
        item.state = queued;
        item.arg = arg;
        m_tasks.append(item);
        ++added;
        // 成对任务：加入「识别字幕」时同时排一条「优化字幕」(AI 校对)，识别完成才执行。
        // 优化不可用(未开自动校对/缺 1.5B 模型)或已有配对任务时不重复排。
        if (op == TaskOp::Subtitle && polishAvailable() && !hasQueuedPolishFor(p)) {
            TaskItem polish;
            polish.id = m_nextId++;
            polish.path = p;
            polish.op = TaskOp::Polish;
            polish.state = queued;
            polish.info = QStringLiteral("等待识别完成…");
            m_tasks.append(polish);
        }
    }
    if (added == 0) {
        if (skipped > 0)
            Logger::instance().info(
                QStringLiteral("无新任务：%1 已有同项在排队/执行").arg(taskOpName(op)));
        return;
    }
    emit tasksChanged();
    Logger::instance().info(
        QStringLiteral("加入 %1 个批量任务：%2").arg(added).arg(taskOpName(op)));
    if (!isRunning())
        start();
}

int TaskManager::addLiveTask(const QString &path, const QString &info)
{
    const int existing = liveTaskId(path);
    if (existing >= 0) {
        setStatus(existing, TaskState::running(), info);
        return existing;
    }
    TaskItem item;
    item.id = m_nextId++;
    item.path = path;
    item.op = TaskOp::Subtitle;
    item.state = TaskState::running();
    item.info = info;
    item.live = true;
    m_tasks.append(item);
    emit tasksChanged();
    return item.id;
}

void TaskManager::updateTask(int id, const QString &state, const QString &info)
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

void TaskManager::cancel()
{
    if (!isRunning())
        return;
    Logger::instance().info(QStringLiteral("用户请求取消批量任务"));
    m_cancelled = true;
    // 静音检测可直接中止子进程，字幕/断点等待其当前结果返回后统一收尾；总结/打标签/识别直接杀 llama
    if (m_detector)
        m_detector->cancel();
    if (m_summaryGen)
        m_summaryGen->stop();
    if (m_labeler)
        m_labeler->stop();
    if (m_clipDetector)
        m_clipDetector->stop();
}

// 退出/关闭时无条件中止所有在跑子进程与留队任务（closeEvent 调用）
void TaskManager::stopAll()
{
    m_cancelled = true;
    if (m_detector)
        m_detector->cancel();
    if (m_summaryGen)
        m_summaryGen->stop();
    if (m_labeler)
        m_labeler->stop();
    if (m_clipDetector)
        m_clipDetector->stop();
    if (m_denoiseProc) {
        m_denoiseProc->kill();
        m_denoiseProc->deleteLater();
        m_denoiseProc = nullptr;
    }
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
        if (item.state == TaskState::running()) {
            // 进行中的批量任务（字幕/断点/静音）不可移除；
            // 监视型实时字幕、总结、AI打关键词、AI断点识别 可移除（LLM 类需先停对应进程）
            if (!wasLive && item.op != TaskOp::Summary && item.op != TaskOp::ClipLabel
                && item.op != TaskOp::AiDetect)
                continue;
            if (!wasLive && item.op == TaskOp::Summary && m_summaryGen)
                m_summaryGen->stop();
            if (!wasLive && item.op == TaskOp::ClipLabel && m_labeler) {
                m_labeler->stop();
                m_clipStartSnapshot.clear();
            }
            if (!wasLive && item.op == TaskOp::AiDetect && m_clipDetector)
                m_clipDetector->stop();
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
        const QString &s = m_tasks.at(i).state;
        if (s == TaskState::ok() || s == TaskState::fail() || s == TaskState::cancelled()) {
            m_tasks.removeAt(i);
            changed = true;
        }
    }
    if (changed)
        emit tasksChanged();
}

bool TaskManager::hasPendingSubtitleFor(const QString &path) const
{
    // 该视频仍有排队/执行中的字幕生成（含当前片实时识别的 live 行）→ 总结必须先等它
    for (const TaskItem &t : m_tasks)
        if (t.path == path && t.op == TaskOp::Subtitle
            && (t.state == TaskState::queued() || t.state == TaskState::running()))
            return true;
    return false;
}

void TaskManager::processNext()
{
    // 已请求取消：不再执行剩余任务
    if (m_cancelled) {
        abortRest();
        return;
    }
    // 被“等字幕完整”卡住的总结/优化任务：说明补一句等待提示（界面可见，不结束队列）
    for (const TaskItem &t : m_tasks)
        if (t.state == TaskState::queued()
            && (t.op == TaskOp::Summary || t.op == TaskOp::Polish)
            && hasPendingSubtitleFor(t.path))
            setStatus(t.id, TaskState::queued(),
                      QStringLiteral("等待该视频字幕识别完整…"));
    int runnableId = -1;
    bool anyQueued = false;
    for (const TaskItem &t : m_tasks) {
        if (t.state != TaskState::queued())
            continue;
        anyQueued = true;
        if (t.live)
            continue;
        if ((t.op == TaskOp::Summary || t.op == TaskOp::Polish)
            && hasPendingSubtitleFor(t.path))
            continue; // 字幕未完整：留在队列等
        runnableId = t.id;
        break;
    }
    if (runnableId >= 0) {
        runTask(runnableId);
        return;
    }
    if (anyQueued) {
        // 还有排队任务但全被阻塞（等字幕）：不结束队列，等字幕完成事件再唤醒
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
    item.state = TaskState::running();
    item.info.clear();
    emit taskChanged(id);
    emit runningChanged(true);
    emit logMessage(QStringLiteral("开始 %1：%2")
                        .arg(taskOpName(item.op))
                        .arg(QFileInfo(item.path).fileName()));

    switch (item.op) {
    case TaskOp::Subtitle:
        beginSubtitle(item);
        break;
    case TaskOp::Clip:
        beginClip(item);
        break;
    case TaskOp::Silence:
        beginSilence(item);
        break;
    case TaskOp::Summary:
        beginSummary(item);
        break;
    case TaskOp::ClipLabel:
        beginClipLabel(item);
        break;
    case TaskOp::AiDetect:
        beginAiDetect(item);
        break;
    case TaskOp::Polish:
        beginPolish(item);
        break;
    case TaskOp::Denoise:
        beginDenoise(item);
        break;
    }
}

void TaskManager::beginSubtitle(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    SubtitleStore::instance().setRecognized(path, false); // 识别中：未识别完整
    SubtitleStore::instance().setComplete(path, false);   // 识别中：更未“已保存”
    // 引擎实例先建好并挂到成员：cancelTask 需要能对在跑的识别发取消请求（杀进度）
    m_subEngine = createWhisperEngine();
    m_subCancelRequested.store(false); // 引擎 runRange 入口会重置自身标志，取消与否须在此另记一份
    // 重活放入后台线程：ffmpeg 探测时长 + 引擎生成，结束后把结果传回 GUI 线程
    const auto future = QtConcurrent::run([this, id, path, engine = m_subEngine]() {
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
                        setStatus(id, TaskState::running(),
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
        // 取消：run 中途被 requestCancel 打断 → 丢弃全部进度（含已流式写入的部分条目），
        // 并移除配对的「优化字幕」任务（它不该去优化半截字幕）
        const bool cancelled = m_subCancelRequested || engine->cancelRequested();
        if (cancelled)
            partial.clear();
        QMetaObject::invokeMethod(
            this,
            [this, id, path, engine, cues, cancelled]() {
                if (m_subEngine == engine)
                    m_subEngine = nullptr;
                delete engine;
                if (cancelled) {
                    SubtitleStore::instance().removeCues(path);
                    removePolishSiblings(path);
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

void TaskManager::beginSilence(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    const QString ff = SilenceDetector::findFfmpeg();
    if (ff.isEmpty()) {
        finishTask(id, false, QStringLiteral("未找到 ffmpeg"));
        return;
    }
    if (!m_detector) {
        m_detector = new SilenceDetector(this);
        connect(m_detector, &SilenceDetector::progress, this, [this](int pct) {
            const int rid = runningIdIfOp(TaskOp::Silence);
            if (rid < 0)
                return;
            setStatus(rid, TaskState::running(),
                      QStringLiteral("分析静音… %1%").arg(pct));
        });
        connect(m_detector, &SilenceDetector::finished, this,
                [this](const QString &p, const QVector<SilenceRange> &ranges,
                       bool cancelled, const QString &error) {
                    const int rid = m_runningId;
                    // 守卫：回调只认“正在运行的静音任务”（取消后迟到的信号不误伤下一任务）
                    if (rid < 0 || taskIndex(rid) < 0
                        || m_tasks.at(taskIndex(rid)).op != TaskOp::Silence)
                        return;
                    if (cancelled) {
                        if (m_taskCancelActive) {
                            m_taskCancelActive = false;
                            finishCancelled(rid, QStringLiteral("用户取消，已终止分析"));
                        } else {
                            // 整队取消：标记后走 processNext → abortRest 收尾
                            m_cancelled = true;
                            finishCancelled(rid, QStringLiteral("已取消"));
                        }
                        return;
                    }
                    if (!error.isEmpty()) {
                        finishTask(rid, false, error);
                        return;
                    }
                    SilenceStore::instance().setRanges(p, ranges);
                    finishTask(rid, true,
                               ranges.isEmpty()
                                   ? QStringLiteral("未检测到明显静音段")
                                   : QStringLiteral("检测到 %1 段静音").arg(ranges.size()));
                });
    }
    m_detector->start(path, ff, fetchDurationMs(path)); // 时长供进度换算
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
        const QVector<Clip> clips = detectKeywordClips(path, cues, keywords);
        const int n = clips.size();
        QMetaObject::invokeMethod(
            this,
            [this, id, path, clips, n]() {
                if (n > 0)
                    ClipStore::instance().addClips(path, clips);
                finishTask(id, true,
                           n > 0 ? QStringLiteral("新增 %1 个断点").arg(n)
                                 : QStringLiteral("未发现明显段落间隔"));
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
        // 单个实例串行复用：同一时刻至多一个总结 llama 进程
        m_summaryGen = new SummaryGenerator(this);
        connect(m_summaryGen, &SummaryGenerator::stateChanged, this,
                [this](const QString &info) {
                    setStatus(runningIdIfOp(TaskOp::Summary), TaskState::running(), info);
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
    // 结合断点画面：抓取用户自设断点处的帧，交给视觉模型一起总结（在线视觉模型，如 glm-4v-flash）
    if (item.arg == QStringLiteral("frames")) {
        const QString ff = SilenceDetector::findFfmpeg();
        const QVector<Clip> clips = ClipStore::instance().clips(path);
        QVector<Clip> manual;
        for (const Clip &c : clips)
            if (c.type == Clip::Manual)
                manual.append(c);
        if (manual.isEmpty() || ff.isEmpty()) {
            // 无断点/无 ffmpeg：退回纯文本总结
            setStatus(id, TaskState::running(), QStringLiteral("生成总结…"));
            m_summaryGen->generateAsync(path, cues);
            return;
        }
        setStatus(id, TaskState::running(), QStringLiteral("截取断点画面…"));
        const auto future = QtConcurrent::run([this, id, path, ff, manual, cues]() {
            const auto frames = captureBreakpointFrames(ff, path, manual);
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
    setStatus(id, TaskState::running(), QStringLiteral("生成总结…"));
    m_summaryGen->generateAsync(path, cues);
}

void TaskManager::beginClipLabel(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!m_labeler) {
        m_labeler = new ClipLabeler(this);
        connect(m_labeler, &ClipLabeler::stateChanged, this,
                [this](const QString &info) {
                    setStatus(runningIdIfOp(TaskOp::ClipLabel), TaskState::running(), info);
                });
        connect(m_labeler, &ClipLabeler::finished, this,
                [this](const QString &p, const QVector<QString> &labels) {
                    const int rid = runningIdIfOp(TaskOp::ClipLabel);
                    if (rid < 0) {
                        m_clipStartSnapshot.clear();
                        return; // 已被取消/收尾：迟到信号忽略
                    }
                    QVector<Clip> cur = ClipStore::instance().clips(p);
                    int labeled = 0;
                    for (Clip &c : cur) {
                        for (int i = 0; i < m_clipStartSnapshot.size(); ++i) {
                            if (c.start == m_clipStartSnapshot.at(i) && i < labels.size()
                                && !labels.at(i).isEmpty()) {
                                c.label = labels.at(i);
                                ++labeled;
                                break;
                            }
                        }
                    }
                    m_clipStartSnapshot.clear();
                    if (labeled > 0)
                        ClipStore::instance().setClips(p, cur);
                    finishTask(rid, true, QStringLiteral("已为 %1 个断点打关键词").arg(labeled));
                });
        connect(m_labeler, &ClipLabeler::failed, this,
                [this](const QString &, const QString &reason) {
                    m_clipStartSnapshot.clear();
                    const int rid = runningIdIfOp(TaskOp::ClipLabel);
                    if (rid < 0)
                        return;
                    finishTask(rid, false, reason);
                });
    }
    const QVector<Clip> clips = ClipStore::instance().clips(path);
    if (clips.isEmpty()) {
        finishTask(id, false, QStringLiteral("该视频还没有断点"));
        return;
    }
    QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(path);
    if (cues.isEmpty()) {
        finishTask(id, false, QStringLiteral("没有字幕，无法 AI 打关键词"));
        return;
    }
    std::sort(cues.begin(), cues.end(),
              [](const Subtitle::Cue &a, const Subtitle::Cue &b) { return a.start < b.start; });

    QVector<QPair<qint64, qint64>> ranges;
    QVector<QString> texts;
    m_clipStartSnapshot.clear();
    for (const Clip &c : clips) {
        const qint64 e = c.end > c.start ? c.end : c.start;
        QString seg;
        for (const Subtitle::Cue &cue : cues) {
            if (cue.end <= c.start)
                continue;
            if (cue.start > e)
                break;
            if (!seg.isEmpty())
                seg += QLatin1Char(' ');
            seg += cue.text;
            if (seg.size() > 150) {
                seg = seg.left(150) + QStringLiteral("…");
                break;
            }
        }
        const QString t = seg.trimmed();
        if (t.isEmpty())
            continue; // 无字幕覆盖的断点不打
        ranges << qMakePair(c.start, c.end);
        texts << t;
        m_clipStartSnapshot << c.start;
    }
    if (texts.isEmpty()) {
        finishTask(id, false, QStringLiteral("断点均无字幕覆盖，无法打关键词"));
        return;
    }
    setStatus(id, TaskState::running(), QStringLiteral("AI 打关键词…"));
    m_labeler->labelAsync(path, ranges, texts);
}

void TaskManager::beginAiDetect(const TaskItem &item)
{
    const int id = item.id;
    const QString path = item.path;
    if (!m_clipDetector) {
        m_clipDetector = new AiClipDetector(this);
        connect(m_clipDetector, &AiClipDetector::stateChanged, this,
                [this](const QString &info) {
                    setStatus(runningIdIfOp(TaskOp::AiDetect), TaskState::running(), info);
                });
        connect(m_clipDetector, &AiClipDetector::finished, this,
                [this](const QString &p, const QVector<QPair<qint64, QString>> &boundaries) {
                    const int rid = runningIdIfOp(TaskOp::AiDetect);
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
                    if (!clips.isEmpty())
                        ClipStore::instance().addClips(p, clips);
                    finishTask(rid, true,
                               QStringLiteral("AI 识别出 %1 个断点").arg(clips.size()));
                });
        connect(m_clipDetector, &AiClipDetector::failed, this,
                [this](const QString &, const QString &reason) {
                    const int rid = runningIdIfOp(TaskOp::AiDetect);
                    if (rid < 0)
                        return;
                    finishTask(rid, false, reason);
                });
    }
    if (!SubtitleStore::instance().hasCues(path)) {
        finishTask(id, false, QStringLiteral("该视频没有字幕，无法 AI 识别断点"));
        return;
    }
    setStatus(id, TaskState::running(), QStringLiteral("AI 断点识别…"));
    m_clipDetector->detectAsync(path, SubtitleStore::instance().cues(path), item.arg);
}

// ---- 优化字幕（AI 校对）成对任务 ----

bool TaskManager::polishAvailable() const
{
    return AppSettings::autoPolishSubtitles() && LlmUtils::locateLlamaCli().isEmpty() == false
           && QFileInfo::exists(LlmUtils::locateLlamaCli())
           && LlmUtils::locateGguf(AppSettings::polishModelPath(),
                                   QStringList{QStringLiteral("1.5b")})
                  .isEmpty() == false;
}

bool TaskManager::hasQueuedPolishFor(const QString &path) const
{
    for (const TaskItem &t : m_tasks)
        if (t.path == path && t.op == TaskOp::Polish
            && (t.state == TaskState::queued() || t.state == TaskState::running()))
            return true;
    return false;
}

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
        connect(m_polisher, &TextPolisher::chunkFinished, this, [this](const QString &p) {
            if (m_polishTaskId < 0 || m_polishTaskId != m_runningId)
                return; // 已取消/已收尾/已切到别的任务：迟到信号忽略
            runPolishNext();
        });
    }
    if (!m_polisher->available()) {
        finishTask(id, false, QStringLiteral("AI 优化不可用（缺 llama-cli 或 1.5B 模型）"));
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
    runPolishNext(); // 状态文案由 runPolishNext 按块刷新
}

void TaskManager::runPolishNext()
{
    if (m_polishQueue.isEmpty()) {
        const int id = m_polishTaskId;
        m_polishTaskId = -1;
        finishTask(id, true, QStringLiteral("已优化 %1 条字幕").arg(m_polishCueCount));
        return;
    }
    const QVector<Subtitle::Cue> chunk = m_polishQueue.takeFirst();
    ++m_polishBlockDone;
    if (m_runningId >= 0) {
        const int idx = taskIndex(m_runningId);
        if (idx >= 0 && m_tasks.at(idx).op == TaskOp::Polish)
            setStatus(m_runningId, TaskState::running(),
                      QStringLiteral("AI 优化字幕(块 %1/%2)…")
                          .arg(m_polishBlockDone)
                          .arg(m_polishBlockTotal));
    }
    const int pid = m_polishTaskId;
    const int pidx = pid >= 0 ? taskIndex(pid) : -1;
    if (pidx >= 0)
        m_polisher->polishAsync(m_tasks.at(pidx).path, chunk);
}

// ---- 单任务取消：杀进度 ----

void TaskManager::cancelTask(int id)
{
    const int idx = taskIndex(id);
    if (idx < 0)
        return;
    const TaskItem item = m_tasks.at(idx);
    if (item.live)
        return; // 监视行走 removeTasks（主窗口负责停实时识别）

    if (item.state != TaskState::running()) {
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
        setStatus(id, TaskState::running(), QStringLiteral("正在终止识别…"));
        return;
    case TaskOp::Silence:
        m_taskCancelActive = true;
        if (m_detector)
            m_detector->cancel();
        return; // detector finished(cancelled) 回调里 finishCancelled
    case TaskOp::Summary:
        if (m_summaryGen)
            m_summaryGen->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::ClipLabel:
        if (m_labeler)
            m_labeler->stop();
        m_clipStartSnapshot.clear();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::AiDetect:
        if (m_clipDetector)
            m_clipDetector->stop();
        finishCancelled(id, QStringLiteral("用户取消"));
        return;
    case TaskOp::Polish:
        m_polishTaskId = -1;
        m_polishQueue.clear();
        if (m_polisher)
            m_polisher->cancelFor(item.path); // 在跑的 llama 作废、排队块丢弃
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
    case TaskOp::Clip:
        // 纯文本计算、秒级完成：无法也无须中途终止，等它自然结束
        Logger::instance().info(QStringLiteral("断点检测为快速计算，等待其完成（不可终止）"));
        return;
    }
}

void TaskManager::removePolishSiblings(const QString &path)
{
    bool changed = false;
    for (int i = m_tasks.size() - 1; i >= 0; --i) {
        const TaskItem &t = m_tasks.at(i);
        if (t.path == path && t.op == TaskOp::Polish && t.state == TaskState::queued()) {
            m_tasks.removeAt(i);
            changed = true;
        }
    }
    if (changed)
        emit tasksChanged();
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
    item.state = TaskState::cancelled();
    item.info = message;
    ++m_done;
    emit taskChanged(id);
    emit logMessage(QStringLiteral("%1 · %2：%3")
                        .arg(taskOpName(item.op))
                        .arg(QFileInfo(item.path).fileName())
                        .arg(message));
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
        if (m_tasks.at(idx).state == TaskState::queued() && !m_tasks.at(idx).live)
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
    const QString ff = SilenceDetector::findFfmpeg();
    if (ff.isEmpty()) {
        finishTask(id, false, QStringLiteral("未找到 ffmpeg，无法生成降噪音频"));
        return;
    }
    const QString part = out + QStringLiteral(".part");
    setStatus(id, TaskState::running(), QStringLiteral("生成降噪音频…"));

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

void TaskManager::finishTask(int id, bool ok, const QString &message,
                    const QString &resultText)
{
    const int idx = taskIndex(id);
    if (idx < 0)
        return;
    TaskItem &item = m_tasks[idx];
    item.state = ok ? TaskState::ok() : TaskState::fail();
    item.info = message;
    ++m_done;
    emit taskChanged(id);
    emit logMessage(QStringLiteral("%1 · %2：%3")
                        .arg(taskOpName(item.op))
                        .arg(QFileInfo(item.path).fileName())
                        .arg(message));
    emit taskCompleted(id, item.path, item.op, ok, message, resultText);
    item.resultText.clear();
    m_runningId = -1;
    processNext();
}

void TaskManager::abortRest()
{
    for (TaskItem &t : m_tasks) {
        if (t.state == TaskState::queued()) {
            t.state = TaskState::cancelled();
            t.info = QStringLiteral("队列已取消");
        }
    }
    m_runningId = -1;
    emit tasksChanged();
    emit runningChanged(false);
    emit queueFinished(true);
    Logger::instance().warn(QStringLiteral("批量任务已取消，剩余任务跳过"));
}

void TaskManager::setStatus(int id, const QString &state, const QString &info)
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
    const QString ff = SilenceDetector::findFfmpeg();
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
