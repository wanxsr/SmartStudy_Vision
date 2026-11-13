#include "subtitlecache.h"

#include "historystore.h"
#include "logger.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QStandardPaths>

namespace SubtitleCache {

namespace {
// 旧版按文件散存（AppData/subtitles/<sha1>.json，文件名是路径哈希无法反查视频），
// 改为入库后做一次性清理，旧文件不再有被读到的机会。
void cleanupLegacyFiles()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString dir = base + QStringLiteral("/subtitles");
    if (QDir(dir).exists()) {
        if (QDir(dir).removeRecursively())
            Logger::instance().info(QStringLiteral("字幕成稿：已清理旧版散存文件目录 %1").arg(dir));
    }
}

QJsonArray cuesToJson(const QVector<Subtitle::Cue> &cues)
{
    QJsonArray arr;
    for (const Subtitle::Cue &cue : cues) {
        QJsonObject o;
        o.insert(QStringLiteral("s"), cue.start);
        o.insert(QStringLiteral("e"), cue.end);
        o.insert(QStringLiteral("t"), cue.text);
        if (!cue.translation.trimmed().isEmpty()) // tr 键按需写入；旧缓存无此键=单语
            o.insert(QStringLiteral("tr"), cue.translation);
        o.insert(QStringLiteral("k"), QJsonArray::fromStringList(cue.keywords));
        arr.append(o);
    }
    return arr;
}
} // namespace

bool write(const QString &videoPath, const QVector<Subtitle::Cue> &cues, const QString &model,
           bool complete, bool recognized, bool polished)
{
    cleanupLegacyFiles();
    if (videoPath.isEmpty())
        return false;
    if (cues.isEmpty()) {
        remove(videoPath);
        return true;
    }
    const QFileInfo fi(videoPath);
    if (!HistoryStore::instance().setSubtitleText(
            videoPath, fi.size(), fi.lastModified().toMSecsSinceEpoch(), model,
            QString::fromUtf8(QJsonDocument(cuesToJson(cues)).toJson(QJsonDocument::Compact)),
            complete, recognized, polished))
        return false; // DB 不可用/写失败：调用方（persistSubtitles）可感知而非假成功
    return true;
}

bool tryLoad(const QString &videoPath, QVector<Subtitle::Cue> *outCues, QString *outModel,
             bool *outComplete, bool *outRecognized, bool *outPolished)
{
    cleanupLegacyFiles();
    if (videoPath.isEmpty())
        return false;
    SubtitleTextRecord rec;
    if (!HistoryStore::instance().subtitleTextFor(videoPath, &rec))
        return false;

    // 新鲜度：视频文件被重新生成/改动 → 旧字幕作废，删除记录以免下次再命中
    const QFileInfo fi(videoPath);
    if (!fi.exists() || rec.videoSize != fi.size()
        || rec.videoMtimeMs != fi.lastModified().toMSecsSinceEpoch()) {
        remove(videoPath);
        return false;
    }

    const QJsonArray arr = QJsonDocument::fromJson(rec.cuesJson.toUtf8()).array();
    QVector<Subtitle::Cue> cues;
    cues.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        Subtitle::Cue cue;
        cue.start = o.value(QStringLiteral("s")).toVariant().toLongLong();
        cue.end = o.value(QStringLiteral("e")).toVariant().toLongLong();
        cue.text = o.value(QStringLiteral("t")).toString();
        cue.translation = o.value(QStringLiteral("tr")).toString(); // 旧缓存无 tr = 单语，容忍
        const QJsonArray ks = o.value(QStringLiteral("k")).toArray();
        QStringList kw;
        kw.reserve(ks.size());
        for (const QJsonValue &kv : ks)
            kw << kv.toString();
        cue.keywords = kw;
        if (cue.isValid())
            cues << cue;
    }
    if (cues.isEmpty()) {
        // 一条有效 cue 都解析不出来 = 记录损坏（写坏/旧版本残留）：清掉，
        // 免得每次装载都重复解析失败（与新鲜度分支的"作废即删"治理一致）
        remove(videoPath);
        return false;
    }
    if (outCues)
        *outCues = cues;
    if (outModel)
        *outModel = rec.model;
    if (outComplete)
        *outComplete = rec.complete;
    if (outRecognized)
        *outRecognized = rec.recognized;
    if (outPolished)
        *outPolished = rec.polished;
    return true;
}

bool remove(const QString &videoPath)
{
    cleanupLegacyFiles();
    if (videoPath.isEmpty())
        return false;
    const bool had = HistoryStore::instance().subtitleTextFor(videoPath, nullptr);
    HistoryStore::instance().removeSubtitleText(videoPath);
    return had;
}

} // namespace SubtitleCache
