#include "framegrabber.h"

#include "logger.h"
#include "processregistry.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <algorithm>

namespace FrameGrabber {

QVector<QPair<qint64, QString>> grabFrames(const QString &ffmpeg, const QString &video,
                                           const QVector<Clip> &clips, int maxFrames, int width,
                                           const QString &dir)
{
    QVector<QPair<qint64, QString>> frames;
    if (clips.isEmpty() || ffmpeg.isEmpty() || maxFrames <= 0 || width <= 0)
        return frames;

    QVector<Clip> sorted = clips;
    std::sort(sorted.begin(), sorted.end(),
              [](const Clip &a, const Clip &b) { return a.start < b.start; });
    QVector<int> pickIdx;
    const int total = sorted.size();
    if (total <= maxFrames) {
        for (int i = 0; i < total; ++i)
            pickIdx << i;
    } else {
        const int denom = qMax(1, maxFrames - 1); // maxFrames==1 时退化为取首帧（防除零产生 NaN 下标）
        for (int k = 0; k < maxFrames; ++k)       // 均匀取样，覆盖首尾
            pickIdx << qRound(k * double(total - 1) / denom);
    }

    if (!QDir().mkpath(dir))
        return frames;

    int n = 0;
    for (int idx : pickIdx) {
        const qint64 atMs = qMax<qint64>(0, sorted.at(idx).start + 500);
        // 前缀 card_：与 grabAt 的按秒缓存 frame_<秒>.jpg 区分开——两套键（序号 vs 秒数）
        // 同目录同前缀会让对话嵌帧在视频前几秒命中卡片断点帧（错图错宽）
        const QString jpg = QDir(dir).filePath(QStringLiteral("card_%1.jpg").arg(n));
        QProcess p;
        ProcessRegistry::add(&p); // 退出时统一补杀
        p.start(ffmpeg, {QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                         QStringLiteral("-loglevel"), QStringLiteral("error"),
                         QStringLiteral("-ss"), QString::number(atMs / 1000.0, 'f', 3),
                         QStringLiteral("-i"), video,
                         QStringLiteral("-frames:v"), QStringLiteral("1"),
                         QStringLiteral("-vf"), QStringLiteral("scale=%1:-2").arg(width),
                         QStringLiteral("-q:v"), QStringLiteral("4"),
                         jpg});
        if (p.waitForFinished(20000) && p.exitCode() == 0 && QFileInfo::exists(jpg))
            frames.append({sorted.at(idx).start, jpg});
        else
            Logger::instance().warn(QStringLiteral("抓帧失败 @ %1ms：%2")
                                        .arg(atMs)
                                        .arg(QDir(dir).filePath(QStringLiteral("card_%1.jpg").arg(n))));
        ++n;
    }
    return frames;
}

QString thumbDirFor(const QString &video)
{
    const QString dirName = QString::fromUtf8(
        QCryptographicHash::hash(video.toUtf8(), QCryptographicHash::Md5).toHex().left(12));
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/thumbs/%1").arg(dirName);
}

// 精确时刻单帧（设计见 framegrabber.h）。与 grabFrames 不同：不偏移 +0.5s、
// 按秒命名复用缓存（同一秒重复抓是零成本命中）；文件名前缀 frame_ 与卡片批量的
// card_ 互不重叠，两条缓存链路不会互相喂错分辨率的图。
QString grabAt(const QString &ffmpeg, const QString &video, qint64 ms, int width,
               const QString &dir)
{
    if (ffmpeg.isEmpty() || video.isEmpty() || dir.isEmpty() || width <= 0)
        return QString();
    if (!QDir().mkpath(dir))
        return QString();
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    const QString jpg = QDir(dir).filePath(QStringLiteral("frame_%1.jpg").arg(sec));
    if (QFileInfo::exists(jpg))
        return jpg; // 同秒已抓过：直接复用
    QProcess p;
    ProcessRegistry::add(&p); // 退出时统一补杀
    p.start(ffmpeg, {QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-ss"), QString::number(sec, 'f', 3),
                     QStringLiteral("-i"), video,
                     QStringLiteral("-frames:v"), QStringLiteral("1"),
                     QStringLiteral("-vf"), QStringLiteral("scale=%1:-2").arg(width),
                     QStringLiteral("-q:v"), QStringLiteral("4"),
                     jpg});
    if (p.waitForFinished(20000) && p.exitCode() == 0 && QFileInfo::exists(jpg))
        return jpg;
    Logger::instance().warn(QStringLiteral("抓帧失败 @ %1s：%2").arg(sec).arg(jpg));
    return QString();
}

} // namespace FrameGrabber
