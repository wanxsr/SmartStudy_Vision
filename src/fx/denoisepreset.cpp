#include "denoisepreset.h"

#include "logger.h"
#include "settingsdialog.h"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

namespace DenoisePreset {

namespace {

// 强度 → afftdn 参数（nr=减噪量 dB，nf=噪声底 dB；中档为历史默认值）
struct AfftdnParams
{
    int nr;
    int nf;
};

AfftdnParams afftdnFor(Strength s)
{
    switch (s) {
    case Strength::Light:
        return {8, -25};
    case Strength::Strong:
        return {20, -35};
    case Strength::Medium:
    default:
        return {12, -30};
    }
}

// 强度 → arnndn 干湿比（0=全干原声，1=全湿降噪；轻档保留更多原声细节）
double arnndnMixFor(Strength s)
{
    switch (s) {
    case Strength::Light:
        return 0.60;
    case Strength::Strong:
        return 1.00;
    case Strength::Medium:
    default:
        return 0.80;
    }
}

// 滤镜参数值里的路径转义：反斜杠换正斜杠，盘符冒号**双层**转义——
// filtergraph 解析层先消费一层 '\:'，剩下的裸冒号会被滤镜选项解析层再切一次
//（与导出烧录字幕的 subtitles 滤镜同一机制，实测单层必失败）
QString escapeFilterValue(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path.replace(QLatin1Char(':'), QStringLiteral("\\\\:"));
}

} // namespace

Mode currentMode()
{
    return AppSettings::denoiseMode() == QStringLiteral("ai") ? Mode::Ai : Mode::Standard;
}

Strength currentStrength()
{
    const QString v = AppSettings::denoiseStrength();
    if (v == QStringLiteral("light"))
        return Strength::Light;
    if (v == QStringLiteral("strong"))
        return Strength::Strong;
    return Strength::Medium;
}

QString locateRnnoiseModel()
{
    const QString configured = AppSettings::denoiseModelPath();
    if (!configured.isEmpty() && QFileInfo::exists(configured))
        return configured;
    const QString name = QStringLiteral("sh.rnnn"); // 语音×录音噪声训练，网课场景主选
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).absoluteFilePath(QStringLiteral("tools/rnnoise/") + name),
        QDir::fromNativeSeparators(QCoreApplication::applicationDirPath()
                                   + QStringLiteral("/../../tools/rnnoise/")
                                   + name),
        QDir::fromNativeSeparators(
            QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(name)),
    };
    for (const QString &c : candidates)
        if (QFileInfo::exists(c))
            return c;
    return QString();
}

QString buildDenoiseChain()
{
    QString chain = QStringLiteral("highpass=f=80,lowpass=f=12000,");
    const Strength s = currentStrength();
    if (currentMode() == Mode::Ai) {
        const QString model = locateRnnoiseModel();
        if (!model.isEmpty()) {
            chain += QStringLiteral("arnndn=m=%1:mix=%2")
                         .arg(escapeFilterValue(model),
                              QString::number(arnndnMixFor(s), 'f', 2));
            return chain;
        }
        Logger::instance().warn(
            QStringLiteral("AI 降噪：未找到 rnnoise 模型(tools/rnnoise)，回退标准档 afftdn"));
    }
    const AfftdnParams p = afftdnFor(s);
    chain += QStringLiteral("afftdn=nr=%1:nf=%2:tn=1").arg(p.nr).arg(p.nf);
    return chain;
}

QString denoisedCachePath(const QString &logicalPath)
{
    const QFileInfo fi(logicalPath);
    const QString basis = QStringLiteral("%1|%2|%3")
                              .arg(fi.absoluteFilePath())
                              .arg(fi.size())
                              .arg(fi.lastModified().toMSecsSinceEpoch());
    const QString key = QString::fromUtf8(
        QCryptographicHash::hash(basis.toUtf8(), QCryptographicHash::Md5).toHex().left(16));
    return QDir::temp().filePath(QStringLiteral("ssv_denoise_%1.mkv").arg(key));
}

} // namespace DenoisePreset
