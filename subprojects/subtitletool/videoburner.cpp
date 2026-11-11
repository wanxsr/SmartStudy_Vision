#include "videoburner.h"

#include "fontlibrary.h"
#include "mediautils.h"
#include "subtitletypes.h"

#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

namespace {

// —— 以下 3 个转义/颜色函数移植自主程序 src/export/exportdialog.cpp 匿名空间 ——
// （子项目不编译 exportdialog.cpp；规则久经实测，注释保留原始结论）

// ffmpeg filter 参数里的文件名需要转义：反斜杠换正斜杠，盘符冒号做**双层**转义——
// filtergraph 解析层先消费一层 '\:'，剩下的裸冒号会被 subtitles 滤镜自己的选项解析层
// 再切一次（实测 filename 变成 "C"、路径尾部被当成 original_size 报错），
// 因此必须写 '\\:'（实测单层必失败、双层通过）。（exportdialog.cpp escapeFilterPath）
QString escapeFilterPath(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path.replace(QLatin1Char(':'), QStringLiteral("\\\\:"));
}

// 单引号包裹的滤镜参数值用**单层**转义：引号内的 '\\:' 会被拆成"字面反斜杠+分隔符"
// （实测 fontsdir='D\\:/...' 解析失败），'\:' 才能正确表达字面冒号。
// （exportdialog.cpp escapeFilterPathQuoted）
QString escapeFilterPathQuoted(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path.replace(QLatin1Char(':'), QStringLiteral("\\:"));
}

// 把 QColor 转成 ASS 的 &HBBGGRR 颜色（libass ForceStyle 用，红蓝通道互换）
// （exportdialog.cpp assColor）
QString assColor(const QColor &c)
{
    return QStringLiteral("&H00%1%2%3")
        .arg(c.blue(), 2, 16, QLatin1Char('0'))
        .arg(c.green(), 2, 16, QLatin1Char('0'))
        .arg(c.red(), 2, 16, QLatin1Char('0'))
        .toUpper();
}

} // namespace

namespace VideoBurn {

QString secondsArg(qint64 ms)
{
    return QString::number(ms / 1000.0, 'f', 3);
}

MediaInfo probeMedia(const QString &path)
{
    MediaInfo info;
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty())
        return info;
    QProcess proc;
    proc.start(ff, {QStringLiteral("-hide_banner"), QStringLiteral("-i"), path});
    if (!proc.waitForFinished(10000))
        return info;
    const QString err = QString::fromLocal8Bit(proc.readAllStandardError());
    // 时长：Duration: hh:mm:ss.xx（仿主程序 TaskManager::fetchDurationMs 口径）
    static const QRegularExpression durRe(
        QStringLiteral("Duration:\\s*(\\d+):(\\d+):(\\d+(?:\\.\\d+)?)"));
    const QRegularExpressionMatch dm = durRe.match(err);
    if (dm.hasMatch()) {
        info.durationMs = dm.captured(1).toLongLong() * 3600000
                          + dm.captured(2).toLongLong() * 60000
                          + static_cast<qint64>(dm.captured(3).toDouble() * 1000.0);
    }
    // 分辨率：Stream #N:M ... Video: ... WxH（exportdialog.cpp probeVideoSize 口径）
    static const QRegularExpression sizeRe(
        QStringLiteral("Stream.*Video:.*?(\\d{2,5})x(\\d{2,5})"));
    const QRegularExpressionMatch sm = sizeRe.match(err);
    if (sm.hasMatch())
        info.height = sm.captured(2).toInt();
    return info;
}

QString burnedPathFor(const QString &videoPath)
{
    const QFileInfo fi(videoPath);
    return QDir(fi.absolutePath()).absoluteFilePath(fi.completeBaseName()
                                                    + QStringLiteral("_烧录.mp4"));
}

// 烧录样式公式与主程序 exportdialog.cpp burnStyleSuffix 一致，字号/字体来自子工具
// 控件（fontSizeBase 为主程序口径的画面基准 px），其余样式值取主程序默认（白色、
// 加粗 Bold=1、无描边无阴影、底边距 0）。SRT 由 libass 以 PlayResY=288 渲染 →
// 字号/边距按画面高度等比换算；720 为探测失败时的兜底基准。
// 内置字体只在 Qt 进程内注册，libass（ffmpeg 子进程）看不见——用 fontsdir 喂给
// tools/fonts 目录，按 FontName 匹配，保证烧录字体与下拉选择一致。
QString buildBurnFilter(const QString &srtPath, const QString &fontFamily, int fontSizeBase,
                        int probedHeight)
{
    const int refH = probedHeight > 0 ? probedHeight : 720;
    const int fontSize = qMax(6, qRound(fontSizeBase * 288.0 / refH));
    const int marginV = 2; // 底边距 0（主程序默认）换算后 +2
    const QString family = fontFamily.isEmpty() ? QStringLiteral("sans-serif") : fontFamily;
    QString filter = QStringLiteral("subtitles=%1").arg(escapeFilterPath(srtPath));
    filter += QStringLiteral(":force_style='FontName=%1,FontSize=%2,PrimaryColour=%3,"
                             "Bold=1,Outline=0,Shadow=0,MarginV=%4'")
                  .arg(family)
                  .arg(fontSize)
                  .arg(assColor(QColor(Qt::white)))
                  .arg(marginV);
    const QString fdir = FontLibrary::fontDir();
    if (!fdir.isEmpty())
        filter += QStringLiteral(":fontsdir='%1'").arg(escapeFilterPathQuoted(fdir));
    return filter;
}

QString makeShiftedSrt(const QString &srtPath, qint64 startMs, const QString &tmpDir,
                       const QString &name)
{
    QFile src(srtPath);
    if (!src.open(QIODevice::ReadOnly))
        return QString();
    const QVector<Subtitle::Cue> all = Subtitle::parseSrt(src.readAll());
    // 同 exportdialog.cpp makeSubtitleFile：截段用了 -ss 输入寻址，输出时间轴从 0
    // 开始；烧录字幕必须同步平移，否则截取范围内的字幕会错位（显示成原始绝对时间）
    QVector<Subtitle::Cue> cues;
    cues.reserve(all.size());
    for (const Subtitle::Cue &c : all) {
        if (c.end <= startMs)
            continue; // 完全落在截取点之前
        Subtitle::Cue n = c;
        n.start = qMax<qint64>(0, c.start - startMs);
        n.end = qMax<qint64>(1, c.end - startMs);
        cues.append(n);
    }
    if (cues.isEmpty())
        return QString();
    const QString path = QDir(tmpDir).absoluteFilePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QString();
    f.write(Subtitle::toSrt(cues));
    return path;
}

QString previewClipPathFor(const QString &videoPath, const QString &fontFamily, int fontSizeBase)
{
    const QByteArray key = (videoPath + QLatin1Char('|') + fontFamily + QLatin1Char('|')
                            + QString::number(fontSizeBase))
                               .toUtf8();
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(key, QCryptographicHash::Md5).toHex().left(16));
    return QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
        .absoluteFilePath(QStringLiteral("zhiying_sub_preview_%1.mp4").arg(hash));
}

qint64 outTimeUsFromProgressBuf(const QByteArray &buf)
{
    static const QRegularExpression re(QStringLiteral("out_time_us=(-?\\d+)"));
    qint64 us = -1;
    auto it = re.globalMatch(QString::fromLatin1(buf));
    while (it.hasNext()) {
        const auto m = it.next();
        const qint64 v = m.captured(1).toLongLong();
        if (v >= 0)
            us = v; // 取最后一条有效行（ffmpeg 逐行刷新进度）
    }
    return us;
}

} // namespace VideoBurn
