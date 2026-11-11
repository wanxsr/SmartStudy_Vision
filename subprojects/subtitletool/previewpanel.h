// ===== 烧录效果预览面板：视频时长 50% 处起 30 秒、按烧录滤镜渲染后循环播放 =====
//        与整片烧录共用 VideoBurn::buildBurnFilter（同字体同样式），预览即成品效果；
//        片段由后台 ffmpeg 生成（.part + 原子改名），新请求会取消在途生成；
//        同视频同字体的片段按哈希落 %TEMP%，切回即秒播。
#ifndef PREVIEWPANEL_H
#define PREVIEWPANEL_H

#include <QByteArray>
#include <QString>
#include <QWidget>

class QAudioOutput;
class QLabel;
class QMediaPlayer;
class QProcess;
class QStackedWidget;
class QVideoWidget;

class PreviewPanel : public QWidget
{
    Q_OBJECT
public:
    explicit PreviewPanel(QWidget *parent = nullptr);
    ~PreviewPanel() override;

    // 切换预览目标：视频 + 已生成的 srt + 烧录字体/字号。任一缺失（文件不存在）→ 显示占位。
    // 同视频同样式且片段已生成 → 直接循环播放；否则后台生成后播放。
    void showFor(const QString &videoPath, const QString &srtPath, const QString &fontFamily,
                 int fontSize);
    // 停止播放与生成，回到占位（关窗/清空时用）
    void clear();

private:
    void startGenerate(qint64 totalDurationMs, int probedHeight);
    void playClip();
    void setPlaceholder(const QString &text);

    QStackedWidget *m_stack;    // page 0 = 占位说明，page 1 = 视频画面
    QLabel *m_placeholder;      // 占位文字（待处理提示/生成失败原因）
    QLabel *m_caption;          // 底部说明行：预览起点/时长/字体/生成进度
    QVideoWidget *m_video;
    QMediaPlayer *m_player;
    QAudioOutput *m_audio;

    QString m_videoPath;
    QString m_srtPath;
    QString m_font;
    int m_fontSize = 22;         // 烧录字号基准 px（与窗口数字框同步）
    qint64 m_previewStartMs = 0; // 本次预览片段起点（时长 50% 处）
    qint64 m_previewLenMs = 0;   // 片段长度（≤30s，短视频整段）
    int m_genSeq = 0;            // 生成代次：新请求/清空后作废在途探测与生成回调
    QProcess *m_proc = nullptr;  // 片段生成 ffmpeg（同一时间至多一个）
    QByteArray m_progBuf;        // -progress pipe:1 累积缓冲（勿 readAll 抢占）
    QString m_partPath;          // 生成中间文件（clipPath + .part）
    QString m_clipPath;          // 片段成品（%TEMP% 哈希名）
};

#endif // PREVIEWPANEL_H
