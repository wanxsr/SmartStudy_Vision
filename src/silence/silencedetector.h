// ===== 静音检测器：以子进程调用本机 ffmpeg silencedetect 并异步解析输出为静音段，支持取消。
#ifndef SILENCEDETECTOR_H
#define SILENCEDETECTOR_H

#include <QObject>
#include <QString>
#include <QVector>

#include "silencestore.h"

class QProcess;

// 静音区间检测：调用外部 ffmpeg 的 silencedetect 滤镜，异步解析结果。
// ffmpeg 可执行文件由用户安装/设置；未找到时 finished 会带 error 说明。
class SilenceDetector : public QObject
{
    Q_OBJECT
public:
    explicit SilenceDetector(QObject *parent = nullptr);
    ~SilenceDetector() override;

    bool busy() const { return m_busy; }
    QString currentPath() const { return m_path; }

    // 定位 ffmpeg：环境变量 FFMPEG_BIN → PATH → 常见安装位置
    static QString findFfmpeg();

public slots:
    // durationMs 用于进度百分比（≤0 则不报进度）
    void start(const QString &videoPath, const QString &ffmpegPath = QString(),
               qint64 durationMs = -1);
    void cancel();

signals:
    void finished(const QString &videoPath, const QVector<SilenceRange> &ranges,
                  bool cancelled, const QString &error);
    void progress(int percent); // 检测进度 0~99（时长未知时不发）

private:
    void onFinished(int exitCode);
    QProcess *m_proc = nullptr;
    QString m_path;
    bool m_busy = false;
    bool m_cancel = false;
    qint64 m_durationMs = -1;   // 总时长（进度换算）
    QByteArray m_outBuf;        // 累积输出（silencedetect 行 + progress 行）
};

#endif // SILENCEDETECTOR_H
