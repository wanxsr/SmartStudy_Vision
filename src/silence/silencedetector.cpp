#include "silencedetector.h"

#include "settingsdialog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include "processregistry.h"
#include <QRegularExpression>
#include <QStandardPaths>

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

QString SilenceDetector::findFfmpeg()
{
    const QString env = qEnvironmentVariable("FFMPEG_BIN");
    if (!env.isEmpty() && QFileInfo::exists(env))
        return env;

    const QString byPath = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (!byPath.isEmpty())
        return byPath;

    // exe 旁（绿色打包布局）：ffmpeg.exe 与主程序同目录或在 ffmpeg/bin、bin 子目录
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList nearExe = {
        QDir(appDir).absoluteFilePath(QStringLiteral("ffmpeg.exe")),
        QDir(appDir).absoluteFilePath(QStringLiteral("ffmpeg/bin/ffmpeg.exe")),
        QDir(appDir).absoluteFilePath(QStringLiteral("bin/ffmpeg.exe")),
    };
    for (const QString &c : nearExe) {
        if (QFileInfo::exists(c))
            return c;
    }

    const QStringList candidates = {
        QStringLiteral("D:/Tools/ffmpeg/bin/ffmpeg.exe"),
        QStringLiteral("D:/Tools/ffmpeg/ffmpeg.exe"),
        QStringLiteral("C:/ffmpeg/bin/ffmpeg.exe"),
        QStringLiteral("C:/Tools/ffmpeg/bin/ffmpeg.exe"),
    };
    for (const QString &c : candidates) {
        if (QFileInfo::exists(c))
            return c;
    }
    return QString();
}

void SilenceDetector::start(const QString &videoPath, const QString &ffmpegPath,
                            qint64 durationMs)
{
    if (m_busy)
        return;
    const QString ff = ffmpegPath.isEmpty() ? findFfmpeg() : ffmpegPath;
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
    connect(m_proc, &QProcess::readyRead, this, [this]() {
        m_outBuf += m_proc->readAll();
        if (m_durationMs <= 0)
            return;
        // -progress pipe:1 的 key=value 行；取最后一个 out_time_us 换算百分比
        static const QRegularExpression re(QStringLiteral("out_time_us=(-?\\d+)"));
        qint64 last = -1;
        auto it = re.globalMatch(QString::fromUtf8(m_outBuf));
        while (it.hasNext())
            last = it.next().captured(1).toLongLong();
        if (last >= 0)
            emit progress(qBound(0, int(last / 1000.0 * 100.0 / m_durationMs + 0.5), 99));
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

void SilenceDetector::onFinished(int exitCode)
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

    const QString err = cancelled ? QString() : (exitCode == 0 ? QString()
                                                               : QStringLiteral("ffmpeg 返回错误码 %1").arg(exitCode));
    emit finished(path, ranges, cancelled, err);
}
