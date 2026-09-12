#include "whispercliengine.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QVector>

#include "logger.h"
#include "processregistry.h"
#include "asrhelpers.h"
#include "silencedetector.h"

// ===== 真实本地 ASR：whisper.cpp(whisper-cli) 实现 =====
// 说明：跑在后台线程(QtConcurrent)里阻塞执行。音频先经 ffmpeg 抽成 16kHz 单声道 wav，
// 再交给 whisper-cli 以中文识别；识别中逐段打印形如
//   [00:00:00.000 --> 00:00:05.240]  文字
// 的正文到 stdout，据此推进进度并回填字幕条。任一步出错/取消都返回空表。
namespace {

// 结束码
enum class ProcResult { Ok, Failed, Cancelled };

// 运行一个 QProcess 到结束：期间周期性检查取消，并边跑边把 stdout 完整行回调给 onLine
ProcResult runProcess(QProcess &p, const QString &prog, const QStringList &args,
                      const std::function<bool()> &cancelled,
                      const std::function<void(const QString &)> &onLine)
{
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.start(prog, args);
    if (!p.waitForStarted(8000))
        return ProcResult::Failed;
    ProcessRegistry::add(&p); // 退出时统一补杀外部进程

    QByteArray out;
    auto flushLines = [&out, &onLine]() {
        int nl;
        while ((nl = out.indexOf('\n')) >= 0) {
            QString line = QString::fromUtf8(out.left(nl)).trimmed();
            out.remove(0, nl + 1);
            if (onLine && !line.isEmpty())
                onLine(line);
        }
    };

    while (true) {
        if (cancelled()) {
            p.kill();
            p.waitForFinished(3000);
            return ProcResult::Cancelled;
        }
        if (p.state() != QProcess::Running)
            break;
        if (p.waitForReadyRead(150)) {
            out.append(p.readAllStandardOutput());
            p.readAllStandardError(); // stderr(模型加载日志)只排空不解析
            flushLines();
        }
    }
    p.waitForFinished(-1);
    out.append(p.readAllStandardOutput());
    p.readAllStandardError();
    flushLines();
    return (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) ? ProcResult::Ok
                                                                         : ProcResult::Failed;
}

// whisper-cli 正文段行 -> Cue（返回是否解析成功）
const QRegularExpression &segmentLineRe()
{
    static const QRegularExpression re(
        QStringLiteral("^\\[(\\d{1,2}):(\\d{2}):(\\d{2})[.,](\\d{1,3})\\s*-->\\s*"
                       "(\\d{1,2}):(\\d{2}):(\\d{2})[.,](\\d{1,3})\\]\\s*(.*)$"));
    return re;
}

qint64 toMs(int h, int m, int s, int ms) { return h * 3600000LL + m * 60000LL + s * 1000LL + ms; }

// 定位 silero VAD 模型：优先设置项 whisper/vadModel，其次在 whisper 模型与 cli 同目录找
// ggml-silero*.bin。找不到返回空（调用方回退为整段识别，功能不受损）。
QString findVadModel(const QString &modelPath, const QString &cliPath)
{
    QSettings s;
    const QString configured =
        s.value(QStringLiteral("whisper/vadModel")).toString().trimmed();
    if (!configured.isEmpty() && QFileInfo::exists(configured))
        return configured;
    const QStringList dirs{QFileInfo(modelPath).absolutePath(),
                           QFileInfo(cliPath).absolutePath()};
    for (const QString &dir : dirs) {
        const QDir d(dir);
        const QStringList hits =
            d.entryList(QStringList{QStringLiteral("ggml-silero*.bin")}, QDir::Files);
        if (!hits.isEmpty())
            return d.filePath(hits.first());
    }
    return {};
}

} // namespace

WhisperCliEngine::WhisperCliEngine()
{
    QSettings s;
    m_modelPath = s.value(QStringLiteral("whisper/model")).toString().trimmed();
    m_cli = s.value(QStringLiteral("whisper/cli")).toString().trimmed();
}

QVector<Subtitle::Cue> WhisperCliEngine::run(const QString &mediaPath, qint64 durationMs,
                                             const ProgressFn &progress, const CueFn &onCue)
{
    return runRange(mediaPath, 0, durationMs, progress, onCue);
}

QVector<Subtitle::Cue> WhisperCliEngine::runRange(const QString &mediaPath, qint64 startMs,
                                                  qint64 durationMs, const ProgressFn &progress,
                                                  const CueFn &onCue)
{
    m_cancel.store(false);
    if (durationMs <= 0)
        return {};

    auto report = [&progress](int pct, const QString &step) {
        if (progress)
            progress(qBound(0, pct, 100), step);
    };
    auto cancelled = [this]() { return m_cancel.load(); };

    // ---- 0) 校验：cli / 模型 / ffmpeg 齐备才继续 ----
    QString cli = m_cli;
    if (cli.isEmpty())
        cli = QStandardPaths::findExecutable(QStringLiteral("whisper-cli"));
    const QString model = m_modelPath;
    const QString ff = SilenceDetector::findFfmpeg();
    if (cli.isEmpty() || !QFileInfo::exists(cli)) {
        Logger::instance().warn(QStringLiteral("Whisper: 未找到 whisper-cli，请在 设置-通用 指定路径"));
        return {};
    }
    if (model.isEmpty() || !QFileInfo::exists(model)) {
        Logger::instance().warn(
            QStringLiteral("Whisper: 未找到模型文件(ggml-*.bin)，请在 设置-通用 指定路径"));
        return {};
    }
    if (ff.isEmpty()) {
        Logger::instance().warn(QStringLiteral("Whisper: 未找到 ffmpeg，无法提取音频"));
        return {};
    }

    // ---- 1) 有缓存用缓存，没缓存直接从媒体切窗口（不等整片抽取，跳转重锚更跟手）----
    report(2, QStringLiteral("准备音频"));
    QString wav;
    bool sliceOk = false;
    const QString cachedWav = AsrHelpers::cachedWavPathIfReady(mediaPath, durationMs);
    if (!cachedWav.isEmpty())
        wav = AsrHelpers::sliceWindow(cachedWav, startMs, durationMs, ff, true, &sliceOk);
    if (wav.isEmpty() && !ff.isEmpty())
        wav = AsrHelpers::sliceWindow(mediaPath, startMs, durationMs, ff, false, &sliceOk);
    if (wav.isEmpty()) {
        if (!cancelled())
            Logger::instance().warn(QStringLiteral("Whisper: ffmpeg 提取音频失败"));
        return {};
    }
    report(10, QStringLiteral("音频提取完成"));

    // ---- 2) whisper-cli 中文识别 ----
    QVector<Subtitle::Cue> cues;
    report(12, QStringLiteral("语音识别"));
    // 线程数取 CPU 核数并夹在 [4,8]，兼顾长视频速度与不拖垮后台播放
    const int threads = qBound(4, QThread::idealThreadCount(), 8);
    // VAD 切句(可选,默认关)：实测当前 whisper-cli 的 VAD 会把多句语音合并回映射成
    // 几十秒的大段字幕，时间轴严重错位，因此只在设置 whisper/useVad 打开时启用。
    const bool vadEnabled = QSettings()
                                .value(QStringLiteral("whisper/useVad"), false)
                                .toBool();
    const QString vadModel = vadEnabled ? findVadModel(model, cli) : QString();
    if (!vadModel.isEmpty())
        Logger::instance().info(QStringLiteral("Whisper: 启用 VAD 切句(%1)")
                                    .arg(QFileInfo(vadModel).fileName()));
    QProcess whisper;
    const QStringList wa{QStringLiteral("-m"), model,
                         QStringLiteral("-t"), QString::number(threads),
                         QStringLiteral("-l"), QStringLiteral("zh"),
                         QStringLiteral("-f"), wav};
    const QStringList vadArgs{QStringLiteral("--vad"), QStringLiteral("--vad-model"),
                              vadModel};
    auto onLine = [&cues, &report, &onCue, &startMs, durationMs](const QString &raw) {
        const QRegularExpressionMatch m = segmentLineRe().match(raw);
        if (!m.hasMatch())
            return;
        const qint64 start = toMs(m.captured(1).toInt(), m.captured(2).toInt(),
                                  m.captured(3).toInt(), m.captured(4).toInt());
        const qint64 end = toMs(m.captured(5).toInt(), m.captured(6).toInt(),
                                m.captured(7).toInt(), m.captured(8).toInt());
        const QString text = m.captured(9).trimmed();
        if (text.isEmpty())
            return;
        Subtitle::Cue cue;
        cue.start = startMs + start;
        cue.end = qMin(startMs + end, startMs + durationMs);
        cue.text = text;
        // 关键词完全交给用户手动维护，识别阶段不自动填充
        cues << cue;
        if (onCue)
            onCue(cue); // 识别到一条即回传(绝对时间)，供实时叠加
        if (durationMs > 0)
            report(12 + 88 * qBound<qint64>(0, end, durationMs) / durationMs,
                   QStringLiteral("语音识别"));
    };
    ProcResult we = ProcResult::Failed;
    if (!vadModel.isEmpty()) {
        we = runProcess(whisper, cli, wa + vadArgs, cancelled, onLine);
        if (we != ProcResult::Ok && !cancelled()) {
            // 老版 whisper-cli 可能不认识 VAD 参数：清空半途结果，回退整段识别重试
            cues.clear();
            Logger::instance().info(
                QStringLiteral("Whisper: VAD 运行失败，回退为整段识别重试"));
            QProcess whisperRetry;
            we = runProcess(whisperRetry, cli, wa, cancelled, onLine);
        }
    } else {
        we = runProcess(whisper, cli, wa, cancelled, onLine);
    }
    QFile::remove(wav); // 识别结束即删临时音频

    if (we != ProcResult::Ok) {
        if (we == ProcResult::Cancelled)
            return {};
        Logger::instance().warn(QStringLiteral("Whisper: whisper-cli 识别失败(exit=%1)")
                                    .arg(whisper.exitCode()));
        return {};
    }
    report(100, QStringLiteral("语音识别完成"));
    return cues;
}
