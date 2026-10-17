#include "denoisepreset.h"

#include "devroot.h"
#include "logger.h"
#include "mediautils.h"
#include "settingsdialog.h"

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
        // 2026-10-16 实测修正：旧强档 nr=20/nf=-35 噪底反而比中档高 1.3dB（afftdn 的
        // nr 是每频带减噪上限、nf 是噪声底估计，两者非单调——大 nr 会让噪声跟踪误判）。
        // 10 组参数网格实测：nr=18/nf=-30 噪底 -53.1dB（旧强档 -46.3 / 中档 -47.6），
        // 语音保留与其它档一致
        return {18, -30};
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
    QStringList candidates = {
        QDir(appDir).absoluteFilePath(QStringLiteral("tools/rnnoise/") + name),
        QDir::fromNativeSeparators(QCoreApplication::applicationDirPath()
                                   + QStringLiteral("/../../tools/rnnoise/")
                                   + name),
        QDir::fromNativeSeparators(
            QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(name)),
    };
    // 兜底：源码树（编译期注入，见 devroot.h）——exe 误落任何构建目录也能找到
    const QString devDir = DevRoot::candidate(QStringLiteral("tools/rnnoise"));
    if (!devDir.isEmpty())
        candidates << QDir(devDir).absoluteFilePath(name);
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
    // 缓存键 = 路径|大小|mtime + 降噪配置指纹（算法|强度|模型及模型文件戳）。
    // 2026-10-17 修正：旧键只含媒体三要素，改算法/强度/模型后旧副本不失效——
    // 任务队列报"已有副本直接可用"、播放器照播旧副本，降噪设置形同虚设。
    const QString modeName = currentMode() == Mode::Ai ? QStringLiteral("ai")
                                                       : QStringLiteral("standard");
    QString strengthName;
    switch (currentStrength()) {
    case Strength::Light: strengthName = QStringLiteral("light"); break;
    case Strength::Strong: strengthName = QStringLiteral("strong"); break;
    case Strength::Medium: strengthName = QStringLiteral("medium"); break;
    }
    QString cfg = QStringLiteral("%1|%2").arg(modeName, strengthName);
    if (currentMode() == Mode::Ai) {
        const QString model = locateRnnoiseModel();
        if (!model.isEmpty()) {
            const QFileInfo mf(model);
            cfg += QStringLiteral("|%1").arg(model);
            if (mf.exists()) // 模型文件被替换/更新也自动失效重建
                cfg += QStringLiteral("|%1|%2")
                           .arg(mf.size())
                           .arg(mf.lastModified().toMSecsSinceEpoch());
        }
    }
    return QDir::temp().filePath(
        QStringLiteral("ssv_denoise_%1.mkv").arg(MediaUtils::cacheKey(logicalPath, cfg)));
}

} // namespace DenoisePreset
