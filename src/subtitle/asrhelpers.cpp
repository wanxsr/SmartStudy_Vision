#include "asrhelpers.h"

#include "mediautils.h"

#include "logger.h"
#include "processregistry.h"
#include "silencedetector.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QUuid>

namespace AsrHelpers {

namespace {
// 16kHz 16bit 单声道 → 每秒 32000 字节（wav 头 ~44B 忽略）
constexpr qint64 kBytesPerSec = 32000;

QString cachePath(const QString &mediaPath)
{
    return QDir::temp().filePath(
        QStringLiteral("ssv_asr_cache_%1.wav").arg(MediaUtils::cacheKey(mediaPath)));
}

// 缓存完整性（覆盖校验）：文件大小反推的音频时长必须覆盖到所需末端——半截缓存
// 覆不满，且随窗口推进必然失效（切片用缓存时逐窗校验，末端递增）。不依赖调用方
// 传"全片时长"：批量 run() 传全片末端、live 分窗传窗口末端，两路语义自动一致。
// （此前 live 分窗把 45s 窗口长当全片时长传进来，阈值从全片量级掉到 ~1.3MB，
// 历史遗留的半截缓存永久漏检 → 该区间切片为空、字幕静默丢失）
bool cacheValid(const QString &wav, qint64 windowEndMs)
{
    const QFileInfo fi(wav);
    if (!fi.exists() || fi.size() <= 44)
        return false;
    if (windowEndMs <= 0)
        return true; // 未知时长只做存在性检查（配合原子重命名已足够）
    const qint64 wavDurationMs = (fi.size() - 44) * 1000 / kBytesPerSec;
    return wavDurationMs >= windowEndMs;
}
} // namespace

bool hasAudioStream(const QString &mediaPath, const QString &ffmpeg)
{
    if (ffmpeg.isEmpty() || mediaPath.isEmpty())
        return true; // 无 ffmpeg 无从判断：放行，让切片路径给出具体错误
    QProcess p;
    p.start(ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-i"), mediaPath});
    ProcessRegistry::add(&p); // 与本文件其他进程调用一致：退出统一补杀
    if (!p.waitForFinished(10000)) {
        p.kill();
        return true;
    }
    // ffmpeg -i 把媒体信息打到 stderr，音频流形如 "Stream #0:1(...): Audio: aac ..."
    const QString err = QString::fromLocal8Bit(p.readAllStandardError());
    static const QRegularExpression audioRe(
        QStringLiteral("Stream #\\d+:\\d+.*: Audio:"));
    return audioRe.match(err).hasMatch();
}

QString ensureCachedWav(const QString &mediaPath, qint64 durationMs, QString *errorDetail)
{
    if (errorDetail)
        errorDetail->clear();
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty() || mediaPath.isEmpty())
        return {};
    const QString wav = cachePath(mediaPath);
    if (cacheValid(wav, durationMs))
        return wav; // 已缓存且完整
    // 唯一临时名：并发预热互不踩踏，写完原子改名，杜绝读到半截文件
    const QString part = wav + QStringLiteral(".%1.part")
                                   .arg(QUuid::createUuid().toString(QUuid::Id128).left(8));

    // ---- 抽取（有界自动重试）。两类瞬时故障，节奏不同：
    //      ① 一般错误（源被播放器/杀毒短暂占用等）：2/5/10s 快速退避，快败快退；
    //      ② **写入被系统拒绝（Permission denied）**：新构建程序首次运行时 Windows 安全
    //        机制会临时拦截其进程树的所有文件写入（实测首跑被拒、二跑恢复，放行延迟在
    //        分钟级=云端信誉判定），按放行节奏耐心重试约 2.5 分钟（5/10/15/20/30/30/30s），
    //        绝大多数可全自动扛过；真损坏的文件重试仍失败并给出原因。----
    QString errTail;
    bool extracted = false;
    bool denied = false; // 本次失败序列里出现过 Permission denied
    static const QList<int> kFastWaits = {2, 5, 10}; // 一般错误：3 次快速退避
    static const QList<int> kDeniedWaits = {2};      // 写入被拒：进程内重试无效（拦截按进程
    // 启动时判定，实测同进程 140s 内 8 连拒），快速确认后交给上层「重启应用」流程
    for (int attempt = 0;; ++attempt) {
        const QList<int> &waits = denied ? kDeniedWaits : kFastWaits;
        if (attempt > waits.size())
            break; // 重试已尽
        if (attempt > 0)
            QThread::sleep(waits.at(attempt - 1));
        QProcess p;
        p.start(ff, {QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-i"), mediaPath,
                     QStringLiteral("-vn"), QStringLiteral("-ac"), QStringLiteral("1"),
                     QStringLiteral("-ar"), QStringLiteral("16000"),
                     QStringLiteral("-f"), QStringLiteral("wav"), part});
        ProcessRegistry::add(&p);
        if (p.waitForFinished(600000) && p.exitCode() == 0) {
            extracted = true;
            break;
        }
        errTail = QString::fromLocal8Bit(p.readAllStandardError()).right(300).simplified();
        p.kill();
        QFile::remove(part);
        denied = denied || errTail.contains(QStringLiteral("Permission denied"),
                                            Qt::CaseInsensitive);
        const int total = (denied ? kDeniedWaits : kFastWaits).size() + 1;
        Logger::instance().warn(
            QStringLiteral("ASR 缓存：整条音频抽取失败 %1（第 %2/%3 次，exit=%4%5%6）")
                .arg(QFileInfo(mediaPath).fileName())
                .arg(attempt + 1)
                .arg(total)
                .arg(p.exitCode())
                .arg(errTail.isEmpty() ? QString() : QStringLiteral("：%1").arg(errTail))
                .arg(denied ? QStringLiteral("（写入被拒：需重启应用重新评估）")
                            : QString()));
    }
    if (!extracted) {
        Logger::instance().warn(QStringLiteral("ASR 缓存：音频抽取最终失败 %1（重试已尽）")
                                    .arg(QFileInfo(mediaPath).fileName()));
        if (errorDetail)
            *errorDetail = errTail;
        return {};
    }

    // ---- 落盘（循环检测重试：旧缓存 wav 可能正被切片/杀毒占用——remove+rename 都会
    //      失败；占用通常几秒内释放，循环等它，最多 5 次×2s 后放弃并落日志）----
    bool done = false;
    for (int attempt = 0; attempt < 5 && !done; ++attempt) {
        if (attempt > 0)
            QThread::sleep(2);
        if (QFile::exists(wav) && !QFile::remove(wav)) {
            Logger::instance().warn(QStringLiteral("ASR 缓存：旧缓存被占用无法删除 %1"
                                                  "（第 %2/5 次重试，切片/杀毒扫描中？）")
                                        .arg(QFileInfo(wav).fileName())
                                        .arg(attempt + 1));
            continue;
        }
        if (QFile::rename(part, wav)) {
            done = true;
            break;
        }
        Logger::instance().warn(QStringLiteral("ASR 缓存：音频缓存改名失败 %1 → %2"
                                              "（第 %3/5 次重试）")
                                    .arg(QFileInfo(part).fileName(),
                                         QFileInfo(wav).fileName())
                                    .arg(attempt + 1));
    }
    if (!done) {
        QFile::remove(part);
        Logger::instance().warn(QStringLiteral("ASR 缓存：音频缓存持续被占用，放弃本次"
                                              "（%1）").arg(QFileInfo(wav).fileName()));
        if (errorDetail)
            *errorDetail = QStringLiteral("缓存文件被占用（第 5/5 次重试后仍失败）");
        return {};
    }
    Logger::instance().info(QStringLiteral("ASR 缓存：已生成全片音频 %1")
                                .arg(QFileInfo(wav).fileName()));
    return wav;
}

// 查询可用的整片缓存：windowEndMs = 后续切片需要覆盖到的末端（含尾部语境），
// 缓存实际时长不足即视为不可用（调用方回退直接从媒体切窗）
QString cachedWavPathIfReady(const QString &mediaPath, qint64 windowEndMs)
{
    const QString wav = cachePath(mediaPath);
    return cacheValid(wav, windowEndMs) ? wav : QString();
}

void removeCachedWav(const QString &mediaPath)
{
    if (mediaPath.isEmpty())
        return;
    const QString wav = cachePath(mediaPath);
    if (!QFile::remove(wav))
        return; // 不存在或被占用（正在切片读取），后者留给系统临时目录清理
    Logger::instance().info(QStringLiteral("ASR 缓存：已删除 %1")
                                .arg(QFileInfo(wav).fileName()));
    // 同键的半截 .part（预热中断留下的）一并清掉
    const QFileInfo fi(wav);
    const QDir dir = fi.absoluteDir();
    const QStringList parts = dir.entryList(QStringList{fi.fileName() + QStringLiteral(".*")},
                                            QDir::Files);
    for (const QString &p : parts)
        QFile::remove(dir.filePath(p));
}

QString sliceWindow(const QString &sourcePath, qint64 startMs, qint64 durationMs,
                    const QString &ffmpeg, bool fromCache, bool *ok,
                    const QString &targetDir)
{
    if (ok)
        *ok = false;
    // 哈希之外追加每次唯一的后缀：两条识别链路对同一视频同一起点窗口并发切片时
    // 写同一文件会互相踩坏（先完成方 remove 还会删掉对方正要用的切片）
    const QString out = QDir(targetDir.isEmpty() ? QDir::tempPath() : targetDir).filePath(
        QStringLiteral("ssv_asr_slice_%1_%2.wav")
            .arg(QCryptographicHash::hash(
                     QStringLiteral("%1|%2|%3")
                         .arg(sourcePath)
                         .arg(startMs)
                         .arg(durationMs)
                         .toUtf8(),
                     QCryptographicHash::Md5)
                     .toHex()
                     .left(12))
            .arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
    QProcess p;
    QStringList args{QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error")};
    if (startMs > 0)
        args << QStringLiteral("-ss") << QString::number(startMs / 1000.0, 'f', 3);
    if (durationMs > 0)
        args << QStringLiteral("-t") << QString::number(durationMs / 1000.0, 'f', 3);
    args << QStringLiteral("-i") << sourcePath;
    if (fromCache)
        args << QStringLiteral("-acodec") << QStringLiteral("copy"); // PCM 直接转写
    else
        args << QStringLiteral("-vn") << QStringLiteral("-ac") << QStringLiteral("1")
             << QStringLiteral("-ar") << QStringLiteral("16000"); // 从媒体转码 16k 单声道
    args << QStringLiteral("-f") << QStringLiteral("wav") << out;
    p.start(ffmpeg, args);
    ProcessRegistry::add(&p);
    if (!p.waitForFinished(120000) || p.exitCode() != 0) {
        const QString err = QString::fromLocal8Bit(p.readAllStandardError())
                                .simplified()
                                .left(200);
        p.kill();
        QFile::remove(out);
        Logger::instance().warn(QStringLiteral("ASR 切片失败(%1): %2")
                                    .arg(fromCache ? QStringLiteral("缓存")
                                                   : QStringLiteral("媒体"),
                                         err.isEmpty() ? QStringLiteral("无输出") : err));
        return {};
    }
    if (ok)
        *ok = true;
    return out;
}

QVector<QPair<double, double>> speechSpansOfAudio(const QString &audioPath,
                                                  const QString &ffmpeg, double noiseDb)
{
    QVector<QPair<double, double>> speech;
    if (ffmpeg.isEmpty() || audioPath.isEmpty())
        return speech;
    // 门限只排除明显的音乐/静音段，避免误伤弱人声；档位见设置「人声判定灵敏度」
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-nostats"),
                     QStringLiteral("-i"), audioPath,
                     QStringLiteral("-af"),
                     QStringLiteral("silencedetect=noise=%1dB:d=0.5").arg(noiseDb),
                     QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")});
    ProcessRegistry::add(&p);
    if (!p.waitForFinished(60000)) {
        p.kill();
        return speech;
    }
    static const QRegularExpression startRe(
        QStringLiteral("silence_start:\\s*(-?\\d+(?:\\.\\d+)?)"));
    static const QRegularExpression endRe(QStringLiteral("silence_end:\\s*(\\d+(?:\\.\\d+)?)"));
    double speechStart = 0.0;
    bool inSpeech = true;
    const QStringList lines =
        QString::fromLocal8Bit(p.readAllStandardOutput()).split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        QRegularExpressionMatch m = startRe.match(line);
        if (m.hasMatch()) {
            const double v = qMax(0.0, m.captured(1).toDouble());
            if (v > speechStart)
                speech << qMakePair(speechStart, v);
            inSpeech = false;
            continue;
        }
        m = endRe.match(line);
        if (m.hasMatch()) {
            speechStart = m.captured(1).toDouble();
            inSpeech = true;
        }
    }
    if (inSpeech)
        speech << qMakePair(speechStart, 1e9); // 到文件尾都是人声
    return speech;
}

void cleanupStaleTempArtifacts()
{
    const QDir tmp = QDir::temp();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    int removed = 0;
    // 窗口切片：ssv_asr_slice_<hash>_<uuid>.wav
    const auto slices = tmp.entryInfoList(QStringList{QStringLiteral("ssv_asr_slice_*.wav")},
                                          QDir::Files);
    for (const QFileInfo &fi : slices) {
        if (now - fi.lastModified().toMSecsSinceEpoch() > 6 * 3600 * 1000LL
            && QFile::remove(fi.absoluteFilePath()))
            ++removed;
    }
    // 半截整片缓存：ssv_asr_cache_<key>.wav.<uuid>.part
    const auto parts = tmp.entryInfoList(QStringList{QStringLiteral("ssv_asr_cache_*.part")},
                                         QDir::Files);
    for (const QFileInfo &fi : parts) {
        if (now - fi.lastModified().toMSecsSinceEpoch() > 24 * 3600 * 1000LL
            && QFile::remove(fi.absoluteFilePath()))
            ++removed;
    }
    if (removed > 0)
        Logger::instance().info(QStringLiteral("ASR 临时目录：清理崩溃遗留的切片/半截缓存 %1 个")
                                    .arg(removed));
}

} // namespace AsrHelpers
