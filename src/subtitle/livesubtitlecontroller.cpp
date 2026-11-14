#include "livesubtitlecontroller.h"

#include "asrhelpers.h"
#include "logger.h"
#include "subtitlestore.h"
#include "asrengine.h"

#include <QFileInfo>
#include <QtConcurrent>
#include <algorithm>

// ===== LiveSubtitleController 实现 =====
// 线程模型：所有状态只在 GUI 线程读写；识别跑在 QtConcurrent 工作线程，
// 每条结果经 invokeMethod 队列回 GUI。跳转重锚通过 m_generation 使在途结果作废。

namespace {

// ---- 覆盖区间工具（自由函数：可被 tools/tests 抽取离屏单测）----

// 严格大于 pos 的第一个已覆盖区间起点；无则 -1。covered 须合并排序。
qint64 coveredStartAfter(const QVector<QPair<qint64, qint64>> &covered, qint64 pos)
{
    for (const auto &r : covered)
        if (r.first > pos)
            return r.first; // 已排序：首个即最小
    return -1;
}

// 从 fromMs 起第一个未覆盖位置（越过所有相交区间）；已到片尾(留 1s 余量)返回 -1。
qint64 nextUncovered(const QVector<QPair<qint64, qint64>> &covered, qint64 fromMs,
                     qint64 durationMs)
{
    qint64 pos = qMax<qint64>(0, fromMs);
    bool moved = true;
    while (moved) {
        moved = false;
        for (const auto &r : covered) {
            if (r.first <= pos && pos < r.second) {
                pos = r.second;
                moved = true;
            }
        }
    }
    if (durationMs > 0 && pos >= durationMs - 1000)
        return -1; // 到片尾
    return pos;
}

// 识别窗口长度：maxWindowMs 上限内，右端夹到空洞末端(endLimitMs)与片尾。
// 不夹紧的后果：补洞/回跳窗口越过空洞继续碾过已覆盖区间——mergeIntoStore 的
// 窗口删除会把那里**用户已编辑的字幕**替换成重识别结果（数据丢失），且白烧一遍 CPU。
qint64 windowLenMs(qint64 start, qint64 endLimitMs, qint64 durationMs, qint64 maxWindowMs)
{
    qint64 len = maxWindowMs;
    if (endLimitMs > start)
        len = qMin(len, endLimitMs - start);
    if (durationMs > 0)
        len = qMin(len, durationMs - start);
    return len; // <=0 = 起点已到片尾，无可识别区间
}

} // namespace

LiveSubtitleController::LiveSubtitleController(QObject *parent)
    : QObject(parent)
{
    // 节流落盘定时器：即便 onCue 高频回调，存储写入最多 400ms 一次
    m_pushTimer = new QTimer(this);
    m_pushTimer->setInterval(int(kPushIntervalMs));
    connect(m_pushTimer, &QTimer::timeout, this, [this]() { flushPending(false); });

    // 播放头轮询：驱动"跳转重锚"与"向后填充"
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(500);
    connect(m_pollTimer, &QTimer::timeout, this, [this]() {
        if (m_positionProvider)
            updatePlayhead(m_positionProvider());
    });
}

LiveSubtitleController::~LiveSubtitleController()
{
    stop();
}

void LiveSubtitleController::startFor(const QString &path, qint64 playheadMs,
                                      qint64 durationMs)
{
    if (path.isEmpty())
        return;
    if (m_active && m_path == path) {
        // 已在为该视频工作；若此前是在媒体时长就绪前启动的（duration=0），这里补正
        if (durationMs > 0 && m_durationMs <= 0)
            m_durationMs = durationMs;
        return;
    }
    stop();
    // 引擎就绪预检：模型/CLI 不齐时此前会照常起会话，每个窗口空转失败一次、
    // 无限重试刷屏（用户看到"一直识别中但永远没字幕"）。这里一次性快速失败，
    // 给出明确的修复指引；手动重新生成（engineReady 恢复后）不受影响。
    QString why;
    if (!asrEngineReady(&why)) {
        Logger::instance().warn(QStringLiteral("实时字幕：识别引擎未就绪（%1），已停止识别：%2")
                                    .arg(why, QFileInfo(path).fileName()));
        m_path = path;
        m_active = false;
        emit recognitionFailed(path,
                               QStringLiteral("识别引擎未就绪：%1（请在 设置→引擎 检查模型路径）")
                                   .arg(why));
        return;
    }
    m_path = path;
    m_durationMs = durationMs;
    m_active = true;
    m_nextStartMs = 0;
    m_covered.clear();
    m_emptyRuns = 0;
    m_anyCues = false; // 全程零条字幕时 chainNext 要报失败而不是"识别完整"
    m_lastPush = -1000; // 节流基准随新视频重置：elapsed 归零后旧值会长时间压住流式推送
    m_pushClock.start();
    // 断点续识别：存储里已有上次识别的部分字幕 → 由字幕条推导已覆盖区间，
    // chainNext 会自动跳过这些区间、只补未识别的部分（重复打开不再从头识别）
    seedCoveredFromStore();
    // 预热音频缓存：延后 2s 再后台建全片 16k wav 缓冲，避开起播瞬间的解码争抢
    QTimer::singleShot(2000, this, [this, path, durationMs]() {
        if (m_active && m_path == path)
            QtConcurrent::run([path, durationMs]() {
                AsrHelpers::ensureCachedWav(path, durationMs);
            });
    });
    Logger::instance().info(QStringLiteral("实时字幕：开始滚动识别 %1（锚点 %2s）")
                                .arg(QFileInfo(path).fileName())
                                .arg(playheadMs / 1000));
    emit stateChanged(QStringLiteral("实时字幕识别中"));
    updatePlayhead(playheadMs);
    m_pushTimer->start();
    m_pollTimer->start();
    // 断点续接的关键补丁（2026-10-16）：锚点落在已覆盖区间内时 updatePlayhead 不会
    // 启动任何窗口（isCovered→跳过），而 chainNext 只由 onWindowFinished 驱动——
    // 没有窗口就永远没有 onWindowFinished，识别将**永久停滞**（复现：上次进度覆盖
    // 60s~260s、重开锚点 60s，46 秒零活动）。存在未覆盖区域才补一次 chainNext
    // （从第一个空洞开始填充）。
    // 完全已覆盖且存储确有字幕：上次恰在完成瞬间退出（recognized 没来得及落盘），
    // 直接按“识别完整”收尾——此前什么都不做，监视行永远停在“识别中”、recognized
    // 永远不被置位，每次打开都重走一遍续接流程。全程零字幕的失败判定不在此触发
    //（有种子字幕说明并非零字幕，交给上游按已识别完整固化）
    if (nextUncoveredFrom(m_nextStartMs) >= 0 || nextUncoveredFrom(0) >= 0) {
        chainNext();
    } else if (SubtitleStore::instance().hasCues(m_path)) {
        Logger::instance().info(QStringLiteral("实时字幕：存储字幕已覆盖全片，直接按识别完整处理 %1")
                                    .arg(QFileInfo(m_path).fileName()));
        emit recognitionComplete(m_path);
    }
}

// 由存储中已有的字幕条推导“已识别”区间：相邻条目间隙 ≤3s 合并（连续语音的句间停顿
// ≤0.8s 必然合并；音乐/静音的大间隙成为边界，之后由补洞逻辑重识别或按空段标记）。
// 每段前后各留 0.5s 余量。
void LiveSubtitleController::seedCoveredFromStore()
{
    QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(m_path);
    if (cues.isEmpty())
        return;
    std::sort(cues.begin(), cues.end(),
              [](const Subtitle::Cue &a, const Subtitle::Cue &b) { return a.start < b.start; });
    constexpr qint64 kGapMergeMs = 3000;
    qint64 a = -1, b = -1;
    for (const Subtitle::Cue &c : cues) {
        const qint64 s = qMax<qint64>(0, c.start - 500);
        const qint64 e = c.end + 1500;
        if (a < 0) {
            a = s;
            b = e;
            continue;
        }
        if (s - b <= kGapMergeMs)
            b = qMax(b, e); // 间隙小 → 并入同一段
        else {
            markCovered(a, b);
            a = s;
            b = e;
        }
    }
    if (a >= 0)
        markCovered(a, b);
    if (!m_covered.isEmpty())
        Logger::instance().info(QStringLiteral("实时字幕：检测到已有 %1 段识别进度，从断点续接")
                                    .arg(m_covered.size()));
}

void LiveSubtitleController::stop()
{
    if (!m_active && !m_busy)
        return;
    m_active = false;
    if (m_busy) {
        ++m_generation; // 在途结果作废
        if (m_engine)
            m_engine->requestCancel();
        m_busy = false;
    }
    m_engine.reset();
    m_curStart = m_curEnd = -1;
    m_pending.clear();
    m_pushTimer->stop();
    m_pollTimer->stop();
    emit stateChanged(QString());
}

void LiveSubtitleController::updatePlayhead(qint64 ms)
{
    if (!m_active || m_path.isEmpty() || ms < 0)
        return;
    if (m_busy) {
        // 当前窗口正覆盖此位置（含 +2s 尾部语境：在途窗口的结果本就覆盖该处），
        // 等结果即可——刚过窗口右端就掐掉重锚会浪费一次几乎完成的识别
        const bool insideCurrent = ms >= m_curStart && ms < m_curEnd + 2000;
        if (!insideCurrent && !isCovered(ms)) {
            // 跳到未覆盖区域：中止当前识别，从新播放头重锚（右端夹到空洞末端）
            ++m_generation;
            if (m_engine)
                m_engine->requestCancel();
            m_busy = false;
            m_engine.reset();
            m_curStart = m_curEnd = -1;
            flushPending(true);
            recognizeFrom(ms, coveredStartAfter(m_covered, ms));
        }
        return;
    }
    if (!isCovered(ms))
        recognizeFrom(ms, coveredStartAfter(m_covered, ms));
}

void LiveSubtitleController::recognizeFrom(qint64 anchorMs, qint64 endLimitMs)
{
    if (!m_active || m_busy || m_path.isEmpty())
        return;
    qint64 start = qBound<qint64>(0, anchorMs, qMax<qint64>(0, m_durationMs - 1000));
    const qint64 len = windowLenMs(start, endLimitMs, m_durationMs, kWindowMs);
    if (len <= 0)
        return; // 已到片尾

    m_busy = true;
    m_curStart = start;
    m_curEnd = start + len;
    const int gen = m_generation;
    const QString path = m_path;
    emit stateChanged(QStringLiteral("实时字幕识别中 %1s~%2s")
                          .arg(start / 1000)
                          .arg((start + len) / 1000));

    // 每窗口独立引擎实例：重锚时直接弃用旧的，避免与新窗口互相打断
    std::shared_ptr<AsrEngine> engine(createAsrEngine());
    m_engine = engine;
    engine->resetCancel();

    QtConcurrent::run([this, engine, path, gen, start, len]() {
        const QVector<Subtitle::Cue> cues = engine->runRange(
            path, start, len,
            {/*进度*/},
            [this, gen, path](const Subtitle::Cue &cue) {
                // 工作线程：逐条回传 → 队列回 GUI 线程缓存（节流落盘）
                QMetaObject::invokeMethod(
                    this,
                    [this, gen, path, cue]() {
                        if (!m_active || gen != m_generation || path != m_path)
                            return;
                        m_pending.append(cue);
                        flushPending(false);
                    },
                    Qt::QueuedConnection);
            });
        // 窗口结束 → 回 GUI 线程收尾
        QMetaObject::invokeMethod(
            this,
            [this, engine, gen, path, start, len, cues]() {
                onWindowFinished(gen, path, start, start + len, cues);
            },
            Qt::QueuedConnection);
    });
}

void LiveSubtitleController::onWindowFinished(int gen, const QString &path, qint64 winStart,
                                              qint64 winEnd,
                                              const QVector<Subtitle::Cue> &cues)
{
    if (!m_active || gen != m_generation || path != m_path)
        return; // 已被跳转/停止作废
    m_busy = false;
    m_curStart = m_curEnd = -1;
    m_engine.reset();

    if (!cues.isEmpty()) {
        m_emptyRuns = 0;
        m_anyCues = true;
        flushPending(true); // 先把窗口内逐条缓存一并落盘
        mergeIntoStore(cues, winStart, winEnd);
        markCovered(winStart, winEnd);
    } else {
        // 空结果：可能是纯静音段，也可能是引擎失败。连续 2 个空窗后视为已覆盖
        // （该段无语音），防止对真正无声的视频反复空转
        ++m_emptyRuns;
        Logger::instance().warn(QStringLiteral("实时字幕：窗口 %1s~%2s 无结果(%3)")
                                    .arg(winStart / 1000)
                                    .arg(winEnd / 1000)
                                    .arg(m_emptyRuns >= 2 ? "视为无声段" : "将重试"));
        if (m_emptyRuns >= 2)
            markCovered(winStart, winEnd);
    }
    if (winEnd > m_nextStartMs)
        m_nextStartMs = winEnd;
    chainNext();
}

void LiveSubtitleController::chainNext()
{
    if (!m_active || m_busy)
        return;
    // 先向后填充；正向覆盖完再回头补洞（含开头区间）——保证全片最终都有字幕。
    // 窗口右端夹到空洞末端：补洞只补洞，不碾过已覆盖（可能已被用户编辑）的区间
    qint64 next = nextUncoveredFrom(m_nextStartMs);
    if (next < 0)
        next = nextUncoveredFrom(0);
    if (next < 0) {
        if (!m_anyCues) {
            // 全片覆盖完毕但一条字幕都没有：这是失败不是完成。不置 recognized，
            // 让视频保持可重试（调门限/补引擎文件后重开即可再识别）
            const QString reason = QStringLiteral(
                "未识别到任何人声（可能无音轨、纯音乐或音量过低，也可能是引擎异常）");
            Logger::instance().warn(QStringLiteral("实时字幕：整片零字幕：%1（详见日志）")
                                        .arg(QFileInfo(m_path).fileName()));
            emit stateChanged(QStringLiteral("识别失败：%1").arg(reason));
            emit recognitionFailed(m_path, reason);
            return;
        }
        emit stateChanged(QStringLiteral("本视频字幕已识别完整"));
        Logger::instance().info(QStringLiteral("实时字幕：已覆盖全片 %1")
                                    .arg(QFileInfo(m_path).fileName()));
        emit recognitionComplete(m_path);
        return;
    }
    recognizeFrom(next, coveredStartAfter(m_covered, next));
}

void LiveSubtitleController::markCovered(qint64 startMs, qint64 endMs)
{
    if (endMs <= startMs)
        return;
    QVector<QPair<qint64, qint64>> merged;
    merged.reserve(m_covered.size() + 1);
    qint64 a = startMs, b = endMs;
    for (const auto &r : m_covered) {
        if (r.second < a || r.first > b) {
            merged << r; // 不相交
            continue;
        }
        // 相交则扩张当前合并区间
        a = qMin(a, r.first);
        b = qMax(b, r.second);
    }
    merged << qMakePair(a, b);
    std::sort(merged.begin(), merged.end());
    m_covered = merged;
}

qint64 LiveSubtitleController::nextUncoveredFrom(qint64 fromMs) const
{
    return nextUncovered(m_covered, fromMs, m_durationMs);
}

void LiveSubtitleController::mergeIntoStore(const QVector<Subtitle::Cue> &incoming,
                                            qint64 winStart, qint64 winEnd, bool replaceWindow)
{
    QVector<Subtitle::Cue> all = SubtitleStore::instance().cues(m_path);
    // 窗口重识别的译文保留映射（擦除段收集、batch 段回填，作用域跨两段）
    QHash<qint64, QString> trByStart;
    QHash<qint64, QString> trByStartMoved;
    // 窗口定稿：丢掉落在本窗口内的旧条目，避免窗口重识别后出现重复。存储按 start
    // 有序 → 窗口内旧条目是一段连续区间，二分定边界后整段删除。
    // 删除范围恰为 [winStart, winEnd)：切片内 token 时间戳必 ≥ 窗口起点，本窗结果
    // 不会早于 winStart，无需前伸余量；带前伸反而会删掉前窗跨界的最后一条 cue——
    // 那正是下方边界劈句合并所需的对象。
    // 流式 flush（replaceWindow=false）绝不走这里：识别中的批次只是窗口的切片，
    // 按“批次范围”删会吃掉上一批刚写出的 <1s 碎条（音乐视频常态）且无人重写
    if (replaceWindow) {
        // 擦除窗口内旧条目前保留其译文（2026-11-15 数据传输审计修：窗口重识别/重锚会把
        // 已翻译行打回单语，随后 20s 节流 persist 把回退状态落盘成稿——译文永久丢失）。
        // 同窗重识别产出同一批 start（同音频同引擎），按 start 映射恢复译文。
        const auto beginIt0 = std::lower_bound(all.cbegin(), all.cend(), winStart,
                                               [](const Subtitle::Cue &c, qint64 v) {
                                                   return c.start < v;
                                               });
        const auto endIt0 = std::lower_bound(beginIt0, all.cend(), winEnd,
                                             [](const Subtitle::Cue &c, qint64 v) {
                                                 return c.start < v;
                                             });
        for (auto it = beginIt0; it != endIt0; ++it) {
            if (!it->translation.trimmed().isEmpty())
                trByStart.insert(it->start, it->translation);
        }
        all.erase(beginIt0, endIt0); // 窗口内旧条目整段删除
        trByStartMoved = std::move(trByStart); // 译文映射转交 batch 段回填（incoming 为 const）
    }
    // 窗口边界劈句去重：本窗/本批首条若是前窗已转写句的重复碎片（前窗切片带 +2s
    // 尾部语境，跨界句已在前窗完整产出，本窗从句中起切会把重叠段再转写一遍），
    // 与前一条合并去重。流式与定稿两条路径都过这里：流式让去重即时生效，
    // 定稿（窗口重识别口径）是权威收口
    QVector<Subtitle::Cue> batch = incoming;
    // 新 batch 进表前把译文按 start 回填（引擎新条目 translation 恒空；同窗重识别
    // 产出同一批 start，见上方擦除段的译文保留逻辑）
    for (Subtitle::Cue &c : batch) {
        const auto hit = trByStartMoved.constFind(c.start);
        if (hit != trByStartMoved.constEnd() && c.translation.trimmed().isEmpty())
            c.translation = *hit;
    }
    if (!batch.isEmpty() && !all.isEmpty()) {
        const int prevIdx = int(std::lower_bound(all.cbegin(), all.cend(),
                                                 batch.first().start,
                                                 [](const Subtitle::Cue &c, qint64 v) {
                                                     return c.start < v;
                                                 })
                                - all.cbegin())
                            - 1; // 插入点前最后一条保留的 cue
        if (prevIdx >= 0) {
            const auto merged = Subtitle::mergeBoundaryCues(all.at(prevIdx), batch.first());
            if (merged) {
                all[prevIdx] = *merged;
                batch.removeFirst();
            }
        }
    }
    const auto byStart = [](const Subtitle::Cue &a, const Subtitle::Cue &b) {
        return a.start < b.start;
    };
    if (std::is_sorted(batch.cbegin(), batch.cend(), byStart)) {
        // 两段各自有序：std::merge 代替全量 sort（flushPending 每 400ms 一次，长视频下
        // 全片 copy+sort 是持续开销；归并只要 O(n)）
        QVector<Subtitle::Cue> merged;
        merged.reserve(all.size() + batch.size());
        std::merge(all.cbegin(), all.cend(), batch.cbegin(), batch.cend(),
                   std::back_inserter(merged), byStart);
        all = std::move(merged);
    } else {
        for (const Subtitle::Cue &c : batch)
            all.append(c);
        std::sort(all.begin(), all.end(), byStart);
    }
    SubtitleStore::instance().setCues(m_path, all);
    emit cuesUpdated(m_path);
}

void LiveSubtitleController::flushPending(bool force)
{
    if (m_pending.isEmpty() || !m_active)
        return;
    if (!force && m_pushClock.elapsed() - m_lastPush < kPushIntervalMs)
        return;
    m_lastPush = m_pushClock.elapsed();
    // 识别中的流式落盘：只增量合并（replaceWindow=false）——窗口尚未定稿，不存在
    // “重识别去重”的前提；按批次范围删会误删上一批刚写出的碎条
    qint64 winStart = m_pending.first().start;
    qint64 winEnd = m_pending.last().end;
    QVector<Subtitle::Cue> incoming = m_pending;
    m_pending.clear();
    mergeIntoStore(incoming, winStart, winEnd, /*replaceWindow=*/false);
}

bool LiveSubtitleController::isCovered(qint64 ms) const
{
    // 覆盖模型：区间集合。任何已识别区间内视为覆盖——回跳已看区域立即出字，
    // 跳进未覆盖区域触发重锚；正向填满后 chainNext 会回头补洞（含开头）
    for (const auto &r : m_covered)
        if (r.first <= ms && ms < r.second)
            return true;
    return false;
}
