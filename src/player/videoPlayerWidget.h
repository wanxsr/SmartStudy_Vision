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
#include "subtitletypes.h"
#include <QPair>
#include <QVector>

#include <memory>

class QAudioOutput;
class QComboBox;
class QKeyEvent;
class QLabel;
class QProcess;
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
    qint64 endMs = 0;
    int type = 0; // 0 手动 / 1 关键词 / 2 场景
    QString label;
};

// 视频播放器组件：真实播放(Qt Multimedia) + 自绘视频帧 + 进度条 + 控制栏 + OSD。
// M3 叠加字幕、M5 叠加状态图标并应用实时滤镜、M4 在进度条上绘制断点标记。
class VideoPlayerWidget : public QWidget
{
    Q_OBJECT
public:
    explicit VideoPlayerWidget(QWidget *parent = nullptr);
    ~VideoPlayerWidget() override;

    QMediaPlayer *mediaPlayer() const { return m_player; }
    qint64 durationMs() const;
    qint64 positionMs() const;
    bool hasMedia() const;
    bool isPlaying() const;
    qreal rate() const { return m_currentRate; }
    // 逻辑路径 = 用户打开的课程视频路径（字幕/断点/静音都以它为键）；
    // 开启音频降噪后实际播放的是临时降噪副本，但对外仍报逻辑路径
    QString currentFilePath() const { return m_logicalPath; }
    bool isFullscreen() const { return m_fullscreenStage != nullptr; }

    // ←/→ 快进快退步长（秒，设置 5~30 可调）
    void setSeekStepSeconds(int seconds);
    int seekStepSeconds() const { return m_seekStepSec; }
    void seekByStep(int direction); // direction: +1 快进 / -1 快退

    // 关闭进程用：断开媒体信号 + 停止 + 清源，带超时等后端回到 NoMedia，
    // 规避“seek 进行中销毁 QMediaPlayer 造成的退出死锁”
    void shutdownPlayback();
    // 续播：设置“打开媒体后自动恢复到的位置”（LoadedMedia 时应用，须在 openMedia 前调用）
    void setResumeAfterLoad(qint64 ms) { m_resumePosMs = ms; }
    void setSubtitles(const QVector<Subtitle::Cue> &cues);
    void clearSubtitles();
    void setSubtitleEnabled(bool enabled);
    void setSubtitleHighlight(bool enabled, const QColor &color);
    void setSubtitleHighlightColor(const QColor &color); // 只改高亮色(不改变开关)
    void setSubtitleTextColor(const QColor &color); // 字幕文字颜色(透明背景)
    void setSubtitleFontSize(int px);               // 字幕字号
    void setSubtitleOutline(bool on);               // 字幕描边
    void setSubtitleBgOpacity(int percent);         // 字幕底条不透明度 0~80
    void setSubtitleBottomMargin(int px);           // 字幕底部额外边距
    void setSubtitleWeight(int weight);             // 字幕字重
    void setSubtitleFontFamily(const QString &family); // 字幕字体(空=系统默认)
    void setSubtitleComboIndex(int index);
    bool hasSubtitles() const { return !m_cues.isEmpty(); }
    bool subtitleEnabled() const { return m_subEnabled; }

    // ---- M4 断点 ----
    void setClipMarkers(const QVector<ClipMarker> &markers);
    void setClipMarkersVisible(bool visible);
    void setClipMarkerColor(const QColor &color); // 进度条断点标记颜色(设置可调)
    void setSceneDetectEnabled(bool on);
    bool sceneDetectEnabled() const { return m_sceneDetect; }

    // ---- M5 画质增强 / 智能去静音 ----
    void setEnhanceEnabled(bool on);
    void setDenoiseEnabled(bool on); // 音频降噪：有副本直接换源，无副本发 denoiseCopyRequested 请求生成
    void applyDenoiseCopyIfActive(const QString &logicalPath); // 副本就绪后应用（任务队列回调）
    void removeDenoiseCopy(const QString &logicalPath); // 删除该视频的降噪副本（清理数据用）
    void setSilenceSkipEnabled(bool on);
    void setSilenceRegions(const QVector<QPair<qint64, qint64>> &ranges);
    void setBadgeText(const QString &text);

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
    void denoiseCopyRequested(const QString &logicalPath); // 需要生成降噪音频副本（主窗口入任务队列）
    void sceneClipCandidate(qint64 positionMs);

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override; // 普通窗口 ←/→ 快退快进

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
    void applySkipStepUi(); // 刷新 −N/+N 按钮文案（跟随步长设置）
    void placeStageOverlays(QWidget *stage);
    void showVideoContextMenu(const QPoint &globalPos);
    void enterFullscreen();
    void exitFullscreen();
    static QString formatMs(qint64 ms);
    void updateSubtitle(qint64 positionMs);
    void applySubtitleAt(qint64 positionMs);
    void syncFullscreenSubtitleState(); // 全屏 OSD 字幕状态同步
    void applySubtitleStyle();          // 把文字颜色/字号应用到普通与全屏叠加
    void applyFxConfig();               // 滤镜开关变化时重配置工作线程并刷新当前帧
    // 音频输出设备选择：优先蓝牙，其次系统默认；设备热插拔时自动切换
    void applyPreferredAudioDevice();

    // ---- 音频降噪（源切换方案）----
    // QMediaPlayer 无法实时插音频滤镜，改为后台用 ffmpeg 生成降噪副本
    // （-c:v copy + afftdn → aac），就绪后无缝换源：保存位置/播放态，LoadedMedia 后恢复。
    // 字幕/断点/静音继续挂在逻辑路径上，不受换源影响。
    void loadSource(const QString &actualFile);
    QString denoisedCachePath(const QString &logicalPath) const;
    void swapPlaybackTo(const QString &actualFile, const QString &logicalPath);

    QMediaPlayer *m_player = nullptr;
    QAudioOutput *m_audio = nullptr;
    QMediaDevices m_mediaDevices;
    QVideoSink *m_sink = nullptr;
    QWidget *m_stage = nullptr;
    VideoFrameView *m_view = nullptr;
    QLabel *m_labelPos = nullptr;
    QLabel *m_labelDur = nullptr;
    QLabel *m_labelSubtitle = nullptr;
    QLabel *m_labelBadge = nullptr;
    QSlider *m_seek = nullptr;
    QToolButton *m_btnPlay = nullptr;
    QToolButton *m_btnSkipBack = nullptr; // −N 秒 快退
    QToolButton *m_btnSkipFwd = nullptr;  // ＋N 秒 快进
    QComboBox *m_rateCombo = nullptr;
    QSlider *m_volumeSlider = nullptr;
    QComboBox *m_subtitleCombo = nullptr;
    QToolButton *m_btnFullscreen = nullptr;

    static constexpr int kSliderMax = 1000;
    bool m_seeking = false;
    bool m_endReached = false;
    bool m_endPaused = false;
    QString m_loadedPath;   // 实际播放的媒体文件（可能是降噪副本）
    QString m_logicalPath;  // 逻辑路径（课程视频原路径，对外的 currentFilePath）
    qreal m_currentRate = 1.0;
    QWidget *m_fullscreenStage = nullptr;
    QTimer *m_clickTimer = nullptr;          // 单击=播放/暂停 vs 双击=全屏 判定
    bool m_suppressClickRelease = false;     // 双击序列里第二次抬起的丢弃标记

    // ←/→ 快进快退步长（秒）
    int m_seekStepSec = 10;

    // 音频降噪状态
    bool m_denoiseAudioOn = false;
    QString m_denoiseActiveFile;        // 非空 = 当前实际播放的是降噪副本
    qint64 m_resumePosMs = -1;          // 续播位置（openMedia 时转入 pendingRestore 恢复）
    qint64 m_restoreTarget = -1;        // 恢复校验目标（首个位置回报≈0 时补 seek 用）
    qint64 m_pendingRestorePos = -1;    // 换源后待恢复的播放位置（LoadedMedia 时生效）
    bool m_pendingRestorePlay = false;

    // 字幕
    QVector<Subtitle::Cue> m_cues;
    bool m_subEnabled = false;
    bool m_highlightOn = false; // 字幕编辑器“关键词高亮”：开启则整句以高亮色强调
    QColor m_highlightColor = QColor(QStringLiteral("#FFD700"));
    QColor m_subTextColor = Qt::white; // 字幕文字颜色(透明背景)
    int m_subFontPx = 22;              // 字幕字号
    bool m_subOutline = false;         // 字幕描边
    int m_subBgOpacity = 0;            // 字幕底条不透明度 0~80
    int m_subBottomMargin = 0;         // 字幕底部额外边距
    int m_subWeight = 600;             // 字幕字重
    QString m_subFontFamily;           // 字幕字体族(空=默认)
    qint64 m_activeCueStartMs = -1;

    // 断点标记 + 实时场景检测
    QVector<ClipMarker> m_clipMarkers;
    bool m_markersVisible = true;
    bool m_sceneDetect = false;
    qint64 m_lastSceneSampleMs = -1000;
    qint64 m_lastSceneEmitMs = -100000;
    qint64 m_lastSceneFrameMs = -1;
    std::unique_ptr<SceneChangeDetector> m_sceneDetector;

    // M5：滤镜 + 智能跳静音（降噪已改为音频降噪，见 m_denoiseAudioOn）
    bool m_enhanceOn = false;
    VideoFxWorker *m_fxWorker = nullptr; // 滤镜后台线程(最新帧优先)
    QImage m_lastRaw;                    // 最近一帧原图，供开关滤镜时即时刷新
    bool m_silenceSkip = false;
    QVector<QPair<qint64, qint64>> m_silenceRanges;
    qint64 m_lastSilenceSeekMs = -100000;
};

#endif // VIDEOPLAYERWIDGET_H
