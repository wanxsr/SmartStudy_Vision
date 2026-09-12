#include "livesubtitlecontroller.h"

#include "asrhelpers.h"
#include "logger.h"
#include "subtitlestore.h"
#include "whisperengine.h"

#include <QFileInfo>
#include <QtConcurrent>
#include <algorithm>

// ===== LiveSubtitleController 实现 =====
// 线程模型：所有状态只在 GUI 线程读写；识别跑在 QtConcurrent 工作线程，
// 每条结果经 invokeMethod 队列回 GUI。跳转重锚通过 m_generation 使在途结果作废。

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
    m_path = path;
    m_durationMs = durationMs;
    m_active = true;
    m_nextStartMs = 0;
    m_covered.clear();
    m_emptyRuns = 0;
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
        const bool insideCurrent =
            ms >= m_curStart && ms < m_curEnd; // 当前窗口正覆盖此位置，等结果即可
        if (!insideCurrent && !isCovered(ms)) {
            // 跳到未覆盖区域：中止当前识别，从新播放头重锚
            ++m_generation;
            if (m_engine)
                m_engine->requestCancel();
            m_busy = false;
            m_engine.reset();
            m_curStart = m_curEnd = -1;
            flushPending(true);
            recognizeFrom(ms);
        }
        return;
    }
    if (!isCovered(ms))
        recognizeFrom(ms);
}

void LiveSubtitleController::recognizeFrom(qint64 anchorMs)
{
    if (!m_active || m_busy || m_path.isEmpty())
        return;
    qint64 start = qBound<qint64>(0, anchorMs, qMax<qint64>(0, m_durationMs - 1000));
    qint64 len = kWindowMs;
    if (m_durationMs > 0)
        len = qMin(len, m_durationMs - start);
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
    std::shared_ptr<WhisperEngine> engine(createWhisperEngine());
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
    // 先向后填充；正向覆盖完再回头补洞（含开头区间）——保证全片最终都有字幕
    qint64 next = nextUncoveredFrom(m_nextStartMs);
    if (next < 0)
        next = nextUncoveredFrom(0);
    if (next < 0) {
        emit stateChanged(QStringLiteral("本视频字幕已识别完整"));
        Logger::instance().info(QStringLiteral("实时字幕：已覆盖全片 %1")
                                    .arg(QFileInfo(m_path).fileName()));
        emit recognitionComplete(m_path);
        return;
    }
    recognizeFrom(next);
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
    qint64 pos = qMax<qint64>(0, fromMs);
    bool moved = true;
    while (moved) {
        moved = false;
        for (const auto &r : m_covered) {
            if (r.first <= pos && pos < r.second) {
                pos = r.second;
                moved = true;
            }
        }
    }
    if (m_durationMs > 0 && pos >= m_durationMs - 1000)
        return -1; // 到片尾
    return pos;
}

void LiveSubtitleController::mergeIntoStore(const QVector<Subtitle::Cue> &incoming,
                                            qint64 winStart, qint64 winEnd)
{
    QVector<Subtitle::Cue> all = SubtitleStore::instance().cues(m_path);
    // 丢掉落在本窗口内的旧条目（含窗口前 1s 缓冲区），避免窗口重识别后出现重复
    all.erase(std::remove_if(all.begin(), all.end(),
                             [winStart, winEnd](const Subtitle::Cue &c) {
                                 return c.start >= winStart - 1000 && c.start < winEnd;
                             }),
              all.end());
    for (const Subtitle::Cue &c : incoming)
        all.append(c);
    std::sort(all.begin(), all.end(),
              [](const Subtitle::Cue &a, const Subtitle::Cue &b) { return a.start < b.start; });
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
    // 合并进存储（保留用户已编辑的其他区间），按窗口范围去重
    qint64 winStart = m_pending.first().start;
    qint64 winEnd = m_pending.last().end;
    QVector<Subtitle::Cue> incoming = m_pending;
    m_pending.clear();
    mergeIntoStore(incoming, winStart, winEnd);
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
