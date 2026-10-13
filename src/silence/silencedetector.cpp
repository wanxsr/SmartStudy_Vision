#include "silencedetector.h"

#include "mediautils.h"
#include "settingsdialog.h"

#include <QFileInfo>
#include <QProcess>
#include "processregistry.h"
#include <QRegularExpression>

namespace {
inline qint64 secsToMs(double sec)
{
    return static_cast<qint64>(sec * 1000.0 + 0.5);
}
} // namespace

SilenceDetector::SilenceDetector(QObject *parent)
    : QObject(parent)
{
}

SilenceDetector::~SilenceDetector()
{
    if (m_proc) {
        m_proc->disconnect(this);
        m_proc->kill();
        m_proc->deleteLater();
    }
}

void SilenceDetector::start(const QString &videoPath, const QString &ffmpegPath,
                            qint64 durationMs)
{
    if (m_busy)
        return;
    const QString ff = ffmpegPath.isEmpty() ? MediaUtils::findFfmpeg() : ffmpegPath;
    if (ff.isEmpty()) {
        emit finished(videoPath, {}, false,
                      QStringLiteral("未找到 ffmpeg，无法分析静音。请在设置中配置 ffmpeg 路径。"));
        return;
    }
    if (!QFileInfo::exists(videoPath)) {
        emit finished(videoPath, {}, false, QStringLiteral("视频文件不存在"));
        return;
    }

    m_busy = true;
    m_cancel = false;
    m_path = videoPath;
    m_durationMs = durationMs;
    m_outBuf.clear();

    if (m_proc) {
        m_proc->deleteLater();
        m_proc = nullptr;
    }
    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_proc, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
        onFinished(code);
    });
    // Qt 文档化行为：进程启动失败（FailedToStart，路径存在但不可执行/缺运行库）只发
    // errorOccurred、不发 finished——不在此收尾则 m_busy 永真，此后所有静音分析静默失效。
    // 其余错误类型（Crashed 等）随后必有 finished，交给 finished 路径统一收尾。
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            onFinished(-1, QStringLiteral("ffmpeg 无法启动（路径不可执行或缺少运行库）"));
    });
    connect(m_proc, &QProcess::readyRead, this, [this]() {
        const QByteArray chunk = m_proc->readAll();
        // 进度只需"最新位置"：只扫描本次新增的数据块。对全量累积输出反复跑正则
        // 会在长视频（几十万行 progress 输出）下退化成 O(n²)
        if (m_durationMs > 0) {
            static const QRegularExpression re(QStringLiteral("out_time_us=(-?\\d+)"));
            qint64 last = -1;
            auto it = re.globalMatch(QString::fromUtf8(chunk));
            while (it.hasNext())
                last = it.next().captured(1).toLongLong();
            if (last >= 0)
                emit progress(qBound(0, int(last / 1000.0 * 100.0 / m_durationMs + 0.5), 99));
        }
        m_outBuf += chunk; // 完整解析（silencedetect 行）留给 onFinished
    });

    // 用 null muxer 只解码音频做检测，不落盘；噪声门限/最短时长来自「设置」。
    // -progress pipe:1 供任务行显示百分比（key=value 行与 silencedetect 行互不干扰）
    const double noiseDb = AppSettings::silenceNoiseDb();
    const double minSec = AppSettings::silenceMinSeconds();
    const QString detect = QStringLiteral("silencedetect=noise=%1dB:d=%2")
                               .arg(noiseDb, 0, 'f', 0)
                               .arg(minSec, 0, 'f', 2);
    const QStringList args = {QStringLiteral("-hide_banner"),
                              QStringLiteral("-progress"), QStringLiteral("pipe:1"),
                              QStringLiteral("-i"), videoPath,
                              QStringLiteral("-af"), detect,
                              QStringLiteral("-f"), QStringLiteral("null"),
                              QStringLiteral("-")};
    m_proc->start(ff, args);
    ProcessRegistry::add(m_proc);
}

void SilenceDetector::cancel()
{
    m_cancel = true;
    if (m_proc && m_proc->state() != QProcess::NotRunning) {
        m_proc->kill();
    }
}

void SilenceDetector::onFinished(int exitCode, const QString &startError)
{
    const QString path = m_path;
    const bool cancelled = m_cancel;
    QVector<SilenceRange> ranges;

    if (m_proc) {
        const QString output = QString::fromUtf8(m_outBuf); // readyRead 已累积
        m_outBuf.clear();
        m_proc->deleteLater();
        m_proc = nullptr;
        m_busy = false;
        m_durationMs = -1;

        if (!cancelled && exitCode == 0) {
            QVector<qint64> starts;
            QVector<qint64> ends;
            static const QRegularExpression re(
                QStringLiteral("silence_start:\\s*([0-9.]+)"));
            static const QRegularExpression reEnd(
                QStringLiteral("silence_end:\\s*([0-9.]+)"));
            auto it = re.globalMatch(output);
            while (it.hasNext())
                starts << secsToMs(it.next().captured(1).toDouble());
            auto itE = reEnd.globalMatch(output);
            while (itE.hasNext())
                ends << secsToMs(itE.next().captured(1).toDouble());

            // 若最后一段静音到视频结束没有 silence_end（ffmpeg 未保证 EOF 会补发）：
            // 从输出解析总时长 time= 并把尾段补到文件结束
            qint64 fileEndMs = -1;
            static const QRegularExpression reTime(QStringLiteral("time=(\\d+):(\\d+):([\\d.]+)"));
            auto itt = reTime.globalMatch(output);
            while (itt.hasNext()) {
                const auto m = itt.next();
                const qint64 h = m.captured(1).toLongLong();
                const qint64 mi = m.captured(2).toLongLong();
                const double s = m.captured(3).toDouble();
                fileEndMs = qMax(fileEndMs, h * 3600000 + mi * 60000 + qint64(s * 1000));
            }

            const int n = qMin(starts.size(), ends.size());
            for (int i = 0; i < n; ++i) {
                if (starts[i] + 400 < ends[i])
                    ranges << SilenceRange{starts[i], ends[i]};
            }
            if (starts.size() > ends.size() && fileEndMs > 0) {
                const qint64 tailStart = starts.last();
                if (tailStart + 400 <= fileEndMs)
                    ranges << SilenceRange{tailStart, fileEndMs}; // 结尾静音 ≥400ms 才裁剪
            }
        }
    } else {
        m_busy = false;
    }

    const QString err = cancelled ? QString()
                                  : (!startError.isEmpty() ? startError
                                  : (exitCode == 0 ? QString()
                                                   : QStringLiteral("ffmpeg 返回错误码 %1").arg(exitCode)));
    emit finished(path, ranges, cancelled, err);
}
