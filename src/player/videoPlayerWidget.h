// ===== 视频播放器控件：QtMultimedia 真实播放 + 自绘视频帧 + 进度条/控制栏/OSD。
//        承载字幕叠加(M3)、进度条断点标记与场景检测(M4)、实时滤镜与智能去静音(M5)。
#ifndef VIDEOPLAYERWIDGET_H
#define VIDEOPLAYERWIDGET_H

#include <QColor>
#include <QImage>
#include <QMediaDevices>
#include <QWidget>
#include <QMediaPlayer>

#include "clipdetector.h"
#include "enhanceagent.h"
#include "theme.h"
#include "subtitletypes.h"
#include "videoenhancer.h"
#include <QPair>
#include <QVector>

#include <memory>

class QAudioOutput;
class QComboBox;
class QKeyEvent;
class QLabel;
class QProcess;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QSlider;
class QTimer;
class QToolButton;
class QVideoSink;
class VideoFrameView;
class VideoFxWorker;

// 进度条断点标记（只含跳转/显示所需信息，与 ClipStore 解耦）
struct ClipMarker
{
    qint64 startMs = 0;
    int type = 0; // 0 手动 / 1 关键词 / 2 场景 / 3 AI
    QString label;
    QColor color; // 标记颜色=类型色（手动用设置色），由 MainWindow 按 clipDisplayColor 统一填入，保证面板与进度条重合
};

// 视频播放器组件：真实播放(Qt Multimedia) + 自绘视频帧 + 进度条 + 控制栏 + OSD。
// M3 叠加字幕、M5 叠加状态图标并应用实时滤镜、M4 在进度条上绘制断点标记。
class VideoPlayerWidget : public QWidget
{
    Q_OBJECT
public:
    explicit VideoPlayerWidget(QWidget *parent = nullptr);
    ~VideoPlayerWidget() override;

    qint64 durationMs() const;
    qint64 positionMs() const;
    bool hasMedia() const;
    bool isPlaying() const;
    qreal rate() const { return m_currentRate; }
    // 逻辑路径 = 用户打开的课程视频路径（字幕/断点/静音都以它为键）；
    // 开启音频降噪后实际播放的是临时降噪副本，但对外仍报逻辑路径
    QString currentFilePath() const { return m_logicalPath; }

    // ←/→ 快进快退步长（秒，设置 5~30 可调）
    void setSeekStepSeconds(int seconds);
    void seekByStep(int direction); // direction: +1 快进 / -1 快退

    // 关闭进程用：断开媒体信号 + 停止 + 清源，带超时等后端回到 NoMedia，
    // 规避“seek 进行中销毁 QMediaPlayer 造成的退出死锁”
    void shutdownPlayback();
    // 续播：设置“打开媒体后自动恢复到的位置”（LoadedMedia 时应用，须在 openMedia 前调用）
    void setResumeAfterLoad(qint64 ms) { m_resumePosMs = ms; }
    void setSubtitles(const QVector<Subtitle::Cue> &cues);
    void clearSubtitles();
    void setSubtitleEnabled(bool enabled);
    void setSubtitleHighlightColor(const QColor &color); // 高亮色（标注关键词即自动高亮，无开关）
    void setSubtitleTextColor(const QColor &color); // 字幕文字颜色(透明背景)
    void setSubtitleFontSize(int px);               // 字幕字号
    void setSubtitleOutline(bool on);               // 字幕描边
    void setSubtitleBgOpacity(int percent);         // 字幕底条不透明度 0~80
    void setSubtitleBottomMargin(int px);           // 字幕底部额外边距
    void setSubtitleWeight(int weight);             // 字幕字重
    void setSubtitleFontFamily(const QString &family); // 字幕字体(空=系统默认)
    void setSubtitleComboIndex(int index);
    bool subtitleEnabled() const { return m_subEnabled; }

    // ---- M4 断点 ----
    void setClipMarkers(const QVector<ClipMarker> &markers); // 标记颜色随类型（ClipMarker.color）
    // 场景帧差采样常开：断点候选 + 画质 Agent 场景通知共用（无开关）

    // ---- M5 画质增强 ----
    void setEnhanceEnabled(bool on);
    QWidget *videoSurfaceWidget() const; // 视频画面区域（切换按钮与其等高对齐用）
    int lowerBarHeight() const;          // 浮层控制栏（进度条+控制栏）高度（面板底边对齐用）
    // 画质增强四段参数（色彩/降噪/亮度/锐化，各段开关+强度），设置页保存后调用
    void setEnhanceSettings(const VideoFx::Options &opt);
    void setDenoiseEnabled(bool on); // 音频降噪：有副本直接换源，无副本发 denoiseCopyRequested 请求生成
    void applyDenoiseCopyIfActive(const QString &logicalPath); // 副本就绪后应用（任务队列回调）
    void removeDenoiseCopy(const QString &logicalPath); // 删除该视频的降噪副本（清理数据用）
    void invalidateDenoiseCopy(); // 降噪配置变更：换回原声并删除在播的旧副本（旧缓存键已失效）
    // AI画质副本（离线重制版，开「画质增强」时优先播放它、实时增强链自动旁路防二次增强）
    void applyRemasterCopyIfActive(const QString &logicalPath); // 副本就绪后应用（任务队列回调）
    void removeRemasterCopy(const QString &logicalPath);        // 删除该视频的重制副本（清理数据用）
    bool remasterCopyActive() const { return !m_remasterActiveFile.isEmpty(); }
    void setBadgeText(const QString &text);
    void setBadgeToolTip(const QString &tip); // 徽章悬浮详情（画质 Agent 摘要）
    // 讲义页码浮层（右上角；空文本隐藏）："此刻讲到讲义第 N 页"（pdf_align 对齐数据由主窗口注入）
    void setHandoutPageText(const QString &text);

    // ---- 画质 Agent（增强模式/协作接口，见 EnhanceAgent）----
    void setEnhanceAgentMode(bool on); // 智能模式开：滤镜线程经 Agent 自动调参
    void setKeySegments(const QVector<QPair<qint64, qint64>> &segments); // 重点片段（来自断点库）
    // 用户微调（设置页保存时下发）：offsets 为各段偏移量（用户值-AI基调），<0=该段无微调
    void applyEnhanceUserOffsets(int vivid, int denoise, int tone, int sharpen);
    void clearEnhanceUserOffsets(); // 恢复 AI 全自动
    bool hasEnhanceUserOffsets() const { return m_enhanceAgent.hasUserOffsets(); }
    QString enhanceAgentStatusText() const; // 实时状态文本（设置页轮询展示）
    QString enhanceFfmpegChain() const;     // 当前生效参数的等价 FFmpeg 滤镜串（导出联动用）
    QString enhancePreferenceJson() const;  // 用户偏好样本（持久化）
    void loadEnhancePreferenceJson(const QString &json);
    QImage lastRawFrame() const { return m_lastRaw; }        // 最近原帧（设置页预览用）
    VideoFx::Options enhanceAgentOptions() const { return m_enhanceAgent.lastApplied(); } // Agent 当前参数
    // 当前生效的四段参数（智能=Agent 快照 / 手动=滑杆值）：导出真链重制联动用
    VideoFx::Options currentEnhanceOptions() const
    {
        return m_enhanceAgentMode ? m_enhanceAgent.lastApplied() : m_enhanceOpt;
    }
    bool enhanceEnabled() const { return m_enhanceOn; }

public slots:
    bool openMedia(const QString &filePath);
    void togglePlayPause();
    void setRate(qreal rate);
    void setVolume(int percent);
    void seekToMs(qint64 ms);
    void toggleFullscreen();

signals:
    void mediaLoaded(const QString &filePath, qint64 durationMs);
    void playbackStateChanged(bool playing);
    void fullscreenChanged(bool on);
    void statusMessage(const QString &message);
    void subtitleToggleRequested(bool enabled);
    void subtitlePanelToggled(bool on); // 控制栏「字幕面板」开关（主窗口展开/收起字幕编辑面板）
    void denoiseCopyRequested(const QString &logicalPath); // 需要生成降噪音频副本（主窗口入任务队列）
    void sceneClipCandidate(qint64 positionMs);
    void filesDropped(const QStringList &files); // 拖视频文件到画面（主窗口分发：播放/入课程列表）
    // 全屏下按 B 请求在当前时刻加断点（FullscreenStage 键盘 → 主窗口 addManualClip）
    void addMarkerRequested();
    // 全屏 Ctrl+←/→ 请求上一/下一标签（FullscreenStage → 主窗口 jumpToClip：
    // 菜单 QAction 是 WindowShortcut，在全屏这个独立顶层窗口里不生效）
    void clipJumpRequested(bool next);
    // 画质 Agent 状态流转（工作线程经队列回 GUI）：0 评估中 / 1 已锁定 + 参数摘要
    void enhanceAgentStateChanged(int state, const QString &summary);
    // 播放位置节流回报（500ms；讲义页码浮层等外部消费——QMediaPlayer 的
    // positionChanged 只接内部槽，外部此前只能轮询，这里补一个公开出口）
    void positionMsChanged(qint64 ms);

protected:
    bool eventFilter(QObject *obj, QEvent *event) override; // 含 qApp 级快捷键路由
    bool routeHotkey(QKeyEvent *ke); // 播放快捷键截获判定（见 eventFilter KeyPress 分支）
    void nudgeVolume(int direction); // ↑/↓ 音量微调
    void keyPressEvent(QKeyEvent *event) override; // 普通窗口 ←/→ 快退快进
    void dragEnterEvent(QDragEnterEvent *event) override; // 拖视频到画面直接播放
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private slots:
    void onPlayerStateChanged(QMediaPlayer::PlaybackState state);
    void onMediaStatusChanged(QMediaPlayer::MediaStatus status);
    void onDurationChanged(qint64 ms);
    void onPositionChanged(qint64 ms);
    void onSeekPressed();
    void onSeekMoved(int value);

private:
    void buildUi();
    void updatePlayButton();
    void placeStageOverlays(QWidget *stage);
    // 窗口模式底部控制栏（进度条+控制栏）：常显（2026-09-27 用户要求取消自动隐藏）；
    // 浮层定位随窗口缩放/字幕面板开合跟随，全屏期间整体随播放器隐藏
    void repositionLowerBar();
    void setLowerBarVisible(bool on);
    void wakeLowerBar();
    void showVideoContextMenu(const QPoint &globalPos);
    void enterFullscreen();
    void exitFullscreen();
    static QString formatMs(qint64 ms);
    void updateSubtitle(qint64 positionMs);
    void applySubtitleAt(qint64 positionMs);
    void syncFullscreenSubtitleState(); // 全屏 OSD 字幕状态同步
    void applySubtitleStyle();      // 字幕样式（颜色/字号/描边/底条）统一应用
    void refreshSubtitleNow();      // 样式变化后立即重渲染当前句（同句守卫失效）
    void applyFxConfig();               // 滤镜开关变化时重配置工作线程并刷新当前帧
    // 音频输出设备选择：优先蓝牙，其次系统默认；设备热插拔时自动切换
    void applyPreferredAudioDevice();

    // ---- 音频降噪（源切换方案）----
    // QMediaPlayer 无法实时插音频滤镜，改为后台用 ffmpeg 生成降噪副本
    // （-c:v copy + afftdn → aac），就绪后无缝换源：保存位置/播放态，LoadedMedia 后恢复。
    // 字幕/断点/静音继续挂在逻辑路径上，不受换源影响。
    QString denoisedCachePath(const QString &logicalPath) const;
    void swapPlaybackTo(const QString &actualFile, const QString &logicalPath);

    QMediaPlayer *m_player = nullptr;
    QAudioOutput *m_audio = nullptr;
    QMediaDevices m_mediaDevices;
    QVideoSink *m_sink = nullptr;
    QWidget *m_stage = nullptr;
    QWidget *m_lowerBar = nullptr;   // 窗口模式底部控制栏（进度条+控制栏），常显
    VideoFrameView *m_view = nullptr;    QLabel *m_labelSubtitle = nullptr;
    QLabel *m_labelBadge = nullptr;
    QLabel *m_labelHandoutPage = nullptr; // 讲义页码浮层（右上角，对齐数据驱动）
    qint64 m_lastPosSignalMs = -1;        // positionMsChanged 节流游标
    QSlider *m_seek = nullptr;
    QLabel *m_seekPosLabel = nullptr; // 进度条左侧：当前观看时间
    QLabel *m_seekDurLabel = nullptr; // 进度条右侧：总时长
    QToolButton *m_btnPlay = nullptr;
    QComboBox *m_rateCombo = nullptr;
    QSlider *m_volumeSlider = nullptr;
    QComboBox *m_subtitleCombo = nullptr;
    QToolButton *m_btnSubtitlePanel = nullptr; // 「字幕面板」开关（全屏左边）
    QToolButton *m_btnFullscreen = nullptr;

    static constexpr int kSliderMax = 1000;
    bool m_seeking = false;
    bool m_endReached = false;
    bool m_endPaused = false;
    QString m_loadedPath;   // 实际播放的媒体文件（可能是降噪副本）
    QString m_logicalPath;  // 逻辑路径（课程视频原路径，对外的 currentFilePath）
    qreal m_currentRate = 1.0;
    QWidget *m_fullscreenStage = nullptr;
    bool m_suppressClickRelease = false;     // 双击序列里第二次抬起的丢弃标记

    // ←/→ 快进快退步长（秒）
    int m_seekStepSec = 10;

    // 音频降噪状态
    bool m_denoiseAudioOn = false;
    QString m_denoiseActiveFile;        // 非空 = 当前实际播放的是降噪副本
    QString m_remasterActiveFile;       // 非空 = 当前实际播放的是 AI 画质重制副本
    qint64 m_resumePosMs = -1;          // 续播位置（openMedia 时转入 pendingRestore 恢复）
    qint64 m_restoreTarget = -1;        // 恢复校验目标（首个位置回报≈0 时补 seek 用）
    qint64 m_pendingRestorePos = -1;    // 换源后待恢复的播放位置（LoadedMedia 时生效）
    bool m_pendingRestorePlay = false;

    // 字幕
    QVector<Subtitle::Cue> m_cues;
    bool m_subEnabled = false;
    bool m_highlightOn = true; // 关键词高亮恒开：本句标注了关键词就自动只给关键词着色（2026-09-18 起无开关）
    QColor m_highlightColor = Theme::colorGold();
    QColor m_subTextColor = Qt::white; // 字幕文字颜色(透明背景)
    int m_subFontPx = 22;              // 字幕字号
    bool m_subOutline = false;         // 字幕描边
    int m_subBgOpacity = 0;            // 字幕底条不透明度 0~80
    int m_subBottomMargin = 0;         // 字幕底部额外边距
    int m_subWeight = 600;             // 字幕字重
    QString m_subFontFamily;           // 字幕字体族(空=默认)
    qint64 m_activeCueStartMs = -1;
    QString m_lastSubHtml;        // 同句守卫：已渲染的富文本（避免每 tick 重折行）
    int m_lastSubWrapW = 0;       // 同句守卫：渲染时的可用宽度（窗口变化需重折行）

    // 断点标记 + 实时场景检测（常开：断点候选 + Agent 场景通知共用）
    QVector<ClipMarker> m_clipMarkers;
    qint64 m_lastSceneSampleMs = -1000;
    qint64 m_lastSceneEmitMs = -100000;
    qint64 m_lastSceneFrameMs = -1;
    // 阈值 0.5f 是实际生效口径（与下方帧回调的 diff 比较同源；构造参数曾是死参数）
    std::unique_ptr<SceneChangeDetector> m_sceneDetector =
        std::make_unique<SceneChangeDetector>(0.5f);

    // M5：滤镜 + 智能跳静音（降噪已改为音频降噪，见 m_denoiseAudioOn）
    bool m_enhanceOn = false;
    VideoFx::Options m_enhanceOpt; // 画质增强各段参数（设置页可调，手动模式直通）
    VideoFxWorker *m_fxWorker = nullptr; // 滤镜后台线程(最新帧优先)
    QImage m_lastRaw;                    // 最近一帧原图，供开关滤镜时即时刷新
    // 画质 Agent：智能模式下滤镜线程经它自动调参（规范见 enhanceagent.h）
    EnhanceAgent m_enhanceAgent;
    bool m_enhanceAgentMode = false;
    QString m_enhanceAgentSummary; // 最近一次状态流转的摘要（徽章 tooltip）
};

#endif // VIDEOPLAYERWIDGET_H
