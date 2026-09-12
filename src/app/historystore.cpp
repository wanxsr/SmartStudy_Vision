#include "historystore.h"

#include "logger.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QVariant>

namespace {
const QString kDbFile = QStringLiteral("history.db");
}

HistoryStore &HistoryStore::instance()
{
    static HistoryStore s;
    return s;
}

HistoryStore::HistoryStore(QObject *parent)
    : QObject(parent)
{
    ensureDb();
}

bool HistoryStore::ensureDb()
{
    if (m_dbOk)
        return true;
    if (QSqlDatabase::contains(QStringLiteral("history"))) {
        m_dbOk = true;
        return true;
    }

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty() || !QDir().mkpath(dir)) {
        Logger::instance().error(QStringLiteral("观看历史：无法创建数据目录 %1").arg(dir));
        return false;
    }
    m_dbPath = dir + QLatin1Char('/') + kDbFile;

    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("history"));
    db.setDatabaseName(m_dbPath);
    if (!db.open()) {
        Logger::instance().error(QStringLiteral("观看历史：打开数据库失败 %1：%2")
                                    .arg(m_dbPath, db.lastError().text()));
        return false;
    }
    QSqlQuery q(db);
    bool ok = q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS history("
        "path TEXT PRIMARY KEY,"
        "name TEXT NOT NULL,"
        "last_position_ms INTEGER NOT NULL DEFAULT 0,"
        "duration_ms INTEGER NOT NULL DEFAULT 0,"
        "play_count INTEGER NOT NULL DEFAULT 0,"
        "updated_at INTEGER NOT NULL DEFAULT 0)"));
    if (!ok)
        Logger::instance().error(QStringLiteral("观看历史：建表失败：%1").arg(q.lastError().text()));
    // 字幕成稿文本：与续播记录同库，视频改动经 size/mtime 新鲜度校验后失效
    if (ok && !q.exec(QStringLiteral(
                  "CREATE TABLE IF NOT EXISTS subtitle_text("
                  "path TEXT PRIMARY KEY,"
                  "video_size INTEGER NOT NULL DEFAULT 0,"
                  "video_mtime INTEGER NOT NULL DEFAULT 0,"
                  "model TEXT NOT NULL DEFAULT '',"
                  "cues_json TEXT NOT NULL DEFAULT '[]',"
                  "complete INTEGER NOT NULL DEFAULT 0,"
                  "recognized INTEGER NOT NULL DEFAULT 0,"
                  "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("字幕成稿：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // 旧库迁移：已有 subtitle_text 表补标记列（已存在时 ALTER 报错，忽略即可）。
    // recognized 列缺失 = “两级状态”功能上线前的旧表——旧行只会在成稿时刻写入
    //（识别完整/校对完/编辑），因此一次性补 recognized=1, complete=1，
    // 避免旧成稿被当成“未识别完整”而触发续接任务。迁移后新写入的行不受影响。
    if (ok) {
        bool hadRecognized = false;
        QSqlQuery pi(db);
        if (pi.exec(QStringLiteral("PRAGMA table_info(subtitle_text)"))) {
            while (pi.next()) {
                if (pi.value(1).toString() == QStringLiteral("recognized"))
                    hadRecognized = true;
            }
        }
        q.exec(QStringLiteral(
            "ALTER TABLE subtitle_text ADD COLUMN complete INTEGER NOT NULL DEFAULT 0"));
        if (!hadRecognized) {
            q.exec(QStringLiteral(
                "ALTER TABLE subtitle_text ADD COLUMN recognized INTEGER NOT NULL DEFAULT 0"));
            q.exec(QStringLiteral(
                "UPDATE subtitle_text SET recognized=1, complete=1 WHERE recognized=0"));
            Logger::instance().info(
                QStringLiteral("字幕成稿：旧库标记迁移完成（%1 行视为已保存）")
                    .arg(q.numRowsAffected()));
        }
    }
    m_dbOk = ok;
    return m_dbOk;
}

bool HistoryStore::hasRecord(const QString &path) const
{
    if (!m_dbOk || path.isEmpty())
        return false;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("SELECT 1 FROM history WHERE path = ? LIMIT 1"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return false;
    return true;
}

HistoryRecord HistoryStore::recordFor(const QString &path) const
{
    HistoryRecord r;
    if (!m_dbOk || path.isEmpty())
        return r;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "SELECT path,name,last_position_ms,duration_ms,play_count,updated_at "
        "FROM history WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return r;
    r.path = q.value(0).toString();
    r.name = q.value(1).toString();
    r.lastPositionMs = q.value(2).toLongLong();
    r.durationMs = q.value(3).toLongLong();
    r.playCount = q.value(4).toInt();
    r.updatedAt = q.value(5).toLongLong();
    return r;
}

QList<HistoryRecord> HistoryStore::all() const
{
    QList<HistoryRecord> result;
    if (!m_dbOk)
        return result;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    if (!q.exec(QStringLiteral(
            "SELECT path,name,last_position_ms,duration_ms,play_count,updated_at "
            "FROM history ORDER BY updated_at DESC")))
        return result;
    while (q.next()) {
        HistoryRecord r;
        r.path = q.value(0).toString();
        r.name = q.value(1).toString();
        r.lastPositionMs = q.value(2).toLongLong();
        r.durationMs = q.value(3).toLongLong();
        r.playCount = q.value(4).toInt();
        r.updatedAt = q.value(5).toLongLong();
        result.append(r);
    }
    return result;
}

void HistoryStore::noteOpened(const QString &path)
{
    if (!m_dbOk || path.isEmpty())
        return;
    const QString name = QFileInfo(path).fileName();
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO history(path,name,last_position_ms,duration_ms,play_count,updated_at) "
        "VALUES(?,?,?,?,?,?) "
        "ON CONFLICT(path) DO UPDATE SET play_count = play_count + 1, updated_at = ?"));
    q.addBindValue(path);
    q.addBindValue(name);
    q.addBindValue(0);
    q.addBindValue(0);
    q.addBindValue(1);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("观看历史：noteOpened 失败：%1").arg(q.lastError().text()));
}

void HistoryStore::recordPosition(const QString &path, qint64 positionMs, qint64 durationMs)
{
    if (!m_dbOk || path.isEmpty() || positionMs < 0)
        return;
    // intention：只有"真的播过"才记位置，否则仍可被 noteOpened 保底
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "UPDATE history SET last_position_ms = ?, duration_ms = ?, updated_at = ? WHERE path = ?"));
    q.addBindValue(positionMs);
    q.addBindValue(durationMs);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    q.addBindValue(path);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("观看历史：recordPosition 失败：%1").arg(q.lastError().text()));
}

void HistoryStore::removeRecord(const QString &path)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("DELETE FROM history WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("观看历史：removeRecord 失败：%1").arg(q.lastError().text()));
}

bool HistoryStore::subtitleTextFor(const QString &path, SubtitleTextRecord *out) const
{
    if (!m_dbOk || path.isEmpty())
        return false;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "SELECT path,video_size,video_mtime,model,cues_json,complete,recognized "
        "FROM subtitle_text WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return false;
    if (out) {
        out->path = q.value(0).toString();
        out->videoSize = q.value(1).toLongLong();
        out->videoMtimeMs = q.value(2).toLongLong();
        out->model = q.value(3).toString();
        out->cuesJson = q.value(4).toString();
        out->complete = q.value(5).toInt() != 0;
        out->recognized = q.value(6).toInt() != 0;
    }
    return true;
}

void HistoryStore::setSubtitleText(const QString &path, qint64 videoSize, qint64 videoMtimeMs,
                                   const QString &model, const QString &cuesJson, bool complete,
                                   bool recognized)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO subtitle_text(path,video_size,video_mtime,model,cues_json,complete,recognized,updated_at) "
        "VALUES(?,?,?,?,?,?,?,?) "
        "ON CONFLICT(path) DO UPDATE SET video_size=?, video_mtime=?, model=?, "
        "cues_json=?, complete=?, recognized=?, updated_at=?"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(path);
    q.addBindValue(videoSize);
    q.addBindValue(videoMtimeMs);
    q.addBindValue(model);
    q.addBindValue(cuesJson);
    q.addBindValue(complete ? 1 : 0);
    q.addBindValue(recognized ? 1 : 0);
    q.addBindValue(now);
    q.addBindValue(videoSize);
    q.addBindValue(videoMtimeMs);
    q.addBindValue(model);
    q.addBindValue(cuesJson);
    q.addBindValue(complete ? 1 : 0);
    q.addBindValue(recognized ? 1 : 0);
    q.addBindValue(now);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("字幕成稿：写入失败：%1").arg(q.lastError().text()));
}

void HistoryStore::removeSubtitleText(const QString &path)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("DELETE FROM subtitle_text WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("字幕成稿：删除失败：%1").arg(q.lastError().text()));
}

void HistoryStore::shutdown()
{
    if (!m_dbOk)
        return;
    // 先关闭连接再 removeDatabase；之后不得再有本单例的查询调用
    if (QSqlDatabase::contains(QStringLiteral("history"))) {
        QSqlDatabase db = QSqlDatabase::database(QStringLiteral("history"), false);
        if (db.isValid())
            db.close();
        QSqlDatabase::removeDatabase(QStringLiteral("history"));
    }
    m_dbOk = false;
}