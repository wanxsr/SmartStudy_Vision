// ===== 烧录效果预览面板：视频时长 50% 处起 8 秒、按烧录滤镜渲染的帧序列幻灯片 =====
//        与整片烧录共用 VideoBurn::buildBurnFilter（同字体同字号同样式），预览即成品效果。
//        【不用 QMediaPlayer/Qt Multimedia】——2026-11-12 实测定案：进程一旦加载
//        Multimedia 内置的 FFmpeg 库，会被 Windows 安全机制按"未签名程序内嵌 FFmpeg"
//        行为特征动态拦截其进程树的全部文件写入（音频抽取/日志/烧录全灭）。
//        改为 ffmpeg 直接抽帧（子进程、一次性完成），QTimer 循环轮播，观感即演示。
#ifndef PREVIEWPANEL_H
#define PREVIEWPANEL_H

#include <QByteArray>
#include <QStringList>
#include <QString>
#include <QWidget>

class QLabel;
class QProcess;
class QTimer;
class QStackedWidget;

class PreviewPanel : public QWidget
{
    Q_OBJECT
public:
    explicit PreviewPanel(QWidget *parent = nullptr);
    ~PreviewPanel() override;

    // 切换预览目标：视频 + 已生成的 srt + 烧录字体/字号。任一缺失（文件不存在）→ 显示占位。
    // 预览窗口 = 第一句字幕起的前 8 秒（保证有文本可看）；srt 无任何字幕 → 提示占位。
    // 同视频同样式且帧序列已生成 → 直接轮播；否则后台抽帧后轮播。
    void showFor(const QString &videoPath, const QString &srtPath, const QString &fontFamily,
                 int fontSize);
    // 停止轮播与抽帧，回到占位（关窗/清空时用）
    void clear();

private:
    void startGenerate(qint64 totalDurationMs, int probedHeight);
    void playFrames();
    void setPlaceholder(const QString &text);

    QStackedWidget *m_stack;    // page 0 = 占位说明，page 1 = 帧序列画面
    QLabel *m_placeholder;      // 占位文字（待处理提示/生成失败原因）
    QLabel *m_frame;            // 帧画面（轮播页）
    QLabel *m_caption;          // 底部说明行：预览起点/时长/字体/生成进度

    QString m_videoPath;
    QString m_srtPath;
    QString m_font;
    int m_fontSize = 22;         // 烧录字号基准 px（与窗口数字框同步）
    qint64 m_firstCueMs = -1;    // 第一句字幕起点（预览窗口对齐到它，保证有文本可看）
    qint64 m_previewStartMs = 0; // 本次预览片段起点
    qint64 m_previewLenMs = 0;   // 片段长度（≤8s，短视频整段）
    int m_genSeq = 0;            // 生成代次：新请求/清空后作废在途探测与抽帧回调
    QProcess *m_proc = nullptr;  // 抽帧 ffmpeg（同一时间至多一个）
    QByteArray m_progBuf;        // -progress pipe:1 累积缓冲（勿 readAll 抢占）
    QString m_framesDir;         // 帧序列目录（%TEMP% 哈希名）
    QStringList m_frames;        // 帧文件列表（按序轮播）
    int m_frameIdx = -1;
    QTimer *m_timer = nullptr;   // 轮播驱动（约 5fps）
};

#endif // PREVIEWPANEL_H
