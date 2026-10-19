// GENERATED from src/subtitle/asrhelpers.cpp — do not edit
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QStringLiteral>

// —— 最小 Logger 桩：被抽函数只用到 instance().info ——
class Logger {
public:
    static Logger &instance() { static Logger l; return l; }
    void info(const QString &) {}
    void warn(const QString &) {}
};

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
