#include "mediautils.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace MediaUtils {

QString findFfmpeg()
{
    const QString env = qEnvironmentVariable("FFMPEG_BIN");
    if (!env.isEmpty() && QFileInfo::exists(env))
        return env;

    const QString byPath = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (!byPath.isEmpty())
        return byPath;

    // exe 旁（绿色打包布局）：ffmpeg 与主程序同目录或在 ffmpeg/bin、bin 子目录
    // 二进制名按平台区分（Windows 带 .exe，Linux 无扩展名）
#ifdef Q_OS_WIN
    const QString exeName = QStringLiteral("ffmpeg.exe");
#else
    const QString exeName = QStringLiteral("ffmpeg");
#endif
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList nearExe = {
        QDir(appDir).absoluteFilePath(exeName),
        QDir(appDir).absoluteFilePath(QStringLiteral("ffmpeg/bin/") + exeName),
        QDir(appDir).absoluteFilePath(QStringLiteral("bin/") + exeName),
    };
    for (const QString &c : nearExe) {
        if (QFileInfo::exists(c))
            return c;
    }

#ifdef Q_OS_WIN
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
#endif
    return QString();
}

QString cacheKey(const QString &mediaPath, const QString &extraSalt)
{
    const QFileInfo fi(mediaPath);
    QString basis = QStringLiteral("%1|%2|%3")
                        .arg(fi.absoluteFilePath())
                        .arg(fi.size())
                        .arg(fi.lastModified().toMSecsSinceEpoch());
    if (!extraSalt.isEmpty())
        basis += QStringLiteral("|%1").arg(extraSalt);
    return QString::fromUtf8(
        QCryptographicHash::hash(basis.toUtf8(), QCryptographicHash::Md5).toHex().left(16));
}

QString formatHms(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const qint64 secs = ms / 1000;
    const int h = static_cast<int>(secs / 3600);
    const int m = static_cast<int>((secs % 3600) / 60);
    const int s = static_cast<int>(secs % 60);
    return QStringLiteral("%1:%2:%3")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

} // namespace MediaUtils
