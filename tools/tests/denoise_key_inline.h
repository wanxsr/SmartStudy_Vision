// GENERATED from src/fx/denoisepreset.cpp + src/app/mediautils.cpp — do not edit
#include <QDir>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QString>
#include <QStringLiteral>

// ---- 测试桩：替代 settingsdialog.cpp 里读 QSettings 的实现 ----
namespace DenoisePreset {
enum class Mode { Standard, Ai };
enum class Strength { Light, Medium, Strong };
inline Mode g_mode = Mode::Ai;
inline Strength g_strength = Strength::Medium;
inline QString g_model; // 空=模型缺失
inline Mode currentMode() { return g_mode; }
inline Strength currentStrength() { return g_strength; }
inline QString locateRnnoiseModel() { return g_model; }
} // namespace DenoisePreset

// ---- 抽取：MediaUtils::cacheKey（真实实现） ----
namespace MediaUtils {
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
} // namespace MediaUtils

// ---- 抽取：DenoisePreset::denoisedCachePath（真实实现） ----
namespace DenoisePreset {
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
