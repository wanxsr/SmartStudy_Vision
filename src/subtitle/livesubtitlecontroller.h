// ===== 实时字幕控制器：B 站式"边看边出"的核心。
//        以播放头为锚，按窗口滚动调用 Whisper 识别：先识别用户正在看的片段立即叠加，
//        再顺序向后填充；播放头跳进未覆盖区域时中止当前识别、从新位置重锚。
//        识别结果随到随写入 SubtitleStore（节流），已识别区间永不重复计算。
#ifndef LIVESUBTITLECONTROLLER_H
#define LIVESUBTITLECONTROLLER_H

#include "subtitletypes.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPair>
#include <QTimer>
#include <QVector>
#include <functional>
#include <memory>

class AsrEngine;

class LiveSubtitleController : public QObject
{
    Q_OBJECT
public:
    explicit LiveSubtitleController(QObject *parent = nullptr);
    ~LiveSubtitleController() override;

    // 播放头来源（由主窗口注入，避免直接依赖播放器控件）
    void setPositionProvider(std::function<qint64()> provider) { m_positionProvider = provider; }

    // 为指定视频启动滚动识别；已在跑则忽略
    void startFor(const QString &path, qint64 playheadMs, qint64 durationMs);
    void stop(); // 停止并取消当前识别（保留已识别字幕）
    bool isActiveFor(const QString &path) const { return m_active && m_path == path; }

    // 播放头更新：进入未覆盖区域 → 中止当前窗口并从新位置重锚（B 站跳转即出字的关键）
    void updatePlayhead(qint64 ms);

signals:
    void cuesUpdated(const QString &path);   // 已识别片段写入存储（节流后）
    void stateChanged(const QString &info);  // 进度描述（空串=清空）
    void recognitionComplete(const QString &path); // 全片时长已识别完毕（供触发整片校对等收尾）
    // 全片覆盖完毕但一条字幕都没识别出来：这不是"识别完整"而是识别失败
    // （无音轨/纯音乐/音量过低/引擎异常）。主窗口据此置任务失败且不标 recognized，
    // 保持视频可重试，避免"已识别完整"假成功把该视频焊死
    void recognitionFailed(const QString &path, const QString &reason);

private:
    // endLimitMs > 0 时窗口右端夹到该值（空洞右端）：绝不越界重识别已覆盖区间
    void recognizeFrom(qint64 anchorMs, qint64 endLimitMs = -1);
    void seedCoveredFromStore(); // 由已有字幕条推导已识别区间（断点续识别）
    void onWindowFinished(int gen, const QString &path, qint64 winStart, qint64 winEnd,
                          const QVector<Subtitle::Cue> &cues);
    void chainNext();
    void flushPending(bool force);
    // replaceWindow=true（窗口定稿）：先删窗口内旧条目再并入（重识别去重）；
    // false（识别中流式 flush）：只增量合并不删——音乐视频的 <1s 碎条 cue 会被
    // 下一批 flush 的删除范围吃掉且无人重写，画面上已出的字幕凭空消失到窗口结束
    void mergeIntoStore(const QVector<Subtitle::Cue> &incoming, qint64 winStart,
                        qint64 winEnd, bool replaceWindow = true);
    bool isCovered(qint64 ms) const;
    // 已覆盖区间维护（区间集合而非单游标：锚点从播放头开始后，回跳开头也要能补识别）
    void markCovered(qint64 startMs, qint64 endMs);
    qint64 nextUncoveredFrom(qint64 fromMs) const;

    QString m_path;
    qint64 m_durationMs = 0;
    bool m_active = false;
    bool m_busy = false;
    int m_generation = 0; // 跳转重锚时递增，使在途窗口结果作废
    qint64 m_curStart = -1, m_curEnd = -1; // 进行中窗口
    qint64 m_nextStartMs = 0;              // 向后填充游标
    QVector<QPair<qint64, qint64>> m_covered; // 已识别覆盖的区间（合并排序）
    int m_emptyRuns = 0;                   // 连续空结果数（静音段/失败防护）
    bool m_anyCues = false;                // 本次启动以来是否识别出过字幕（全程零条=失败而非完成）

    QVector<Subtitle::Cue> m_pending; // 待落盘片段（节流合并）
    QElapsedTimer m_pushClock;
    qint64 m_lastPush = -1000;

    std::shared_ptr<AsrEngine> m_engine; // 每窗口独立引擎，重锚时弃用旧的
    QTimer *m_pushTimer = nullptr;
    QTimer *m_pollTimer = nullptr;           // 轮询播放头，驱动重锚/向后填充

    std::function<qint64()> m_positionProvider;

    // 单窗 45s：SenseVoice 约 17 倍实时(含 1.2s 模型加载)，小窗口让"跳转后出字"
    // 延迟压到约 4 秒内，加载开销占比仅 ~3%
    static constexpr qint64 kWindowMs = 45000;
    static constexpr qint64 kPushIntervalMs = 400;
};

#endif // LIVESUBTITLECONTROLLER_H
