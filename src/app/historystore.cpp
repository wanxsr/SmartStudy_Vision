#include "historystore.h"

#include "logger.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QVariant>

namespace {
const QString kDbFile = QStringLiteral("history.db");

// null QString 会被 QSqlQuery 绑定成 SQL NULL，撞 NOT NULL 约束（DEFAULT '' 仅对省略列生效）。
// 典型现场：字幕成稿 model 未知（空）→ subtitle_text.model NOT NULL 写入失败，
// 整份字幕成稿落不了库。所有 NOT NULL 文本列一律先收敛成非 null 空串。
QString nz(const QString &s)
{
    return s.isNull() ? QString(QStringLiteral("")) : s;
}
} // namespace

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
    // 连接可能来自上一次 open() 失败的残留（已注册但未打开）——必须校验 isOpen，
    // 否则会把死连接当可用连接，后续读写全部静默失败
    if (QSqlDatabase::contains(QStringLiteral("history"))) {
        QSqlDatabase existing = QSqlDatabase::database(QStringLiteral("history"), false);
        if (existing.isOpen()) {
            m_dbOk = true;
            m_dbPath = existing.databaseName();
            return true;
        }
        QSqlDatabase::removeDatabase(QStringLiteral("history")); // 清掉死连接后重走创建流程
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
                  "polished INTEGER NOT NULL DEFAULT 0,"
                  "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("字幕成稿：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // 断点标签：ClipStore 序列化的 JSON 字符串，随视频走
    if (ok && !q.exec(QStringLiteral(
                  "CREATE TABLE IF NOT EXISTS clips("
                  "path TEXT PRIMARY KEY,"
                  "clips_json TEXT NOT NULL DEFAULT '[]',"
                  "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("断点标签：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // 文献阅读状态卡 + 跨会话记忆（P0a-3："记得我、能累积"）
    if (ok && !q.exec(QStringLiteral(
                  "CREATE TABLE IF NOT EXISTS paper_reading("
                  "path TEXT PRIMARY KEY,"
                  "status INTEGER NOT NULL DEFAULT 0,"
                  "progress_page INTEGER NOT NULL DEFAULT 0,"
                  "memory_json TEXT NOT NULL DEFAULT '[]',"
                  "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("阅读状态：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // 图表页理解缓存（P1）
    if (ok && !q.exec(QStringLiteral(
                  "CREATE TABLE IF NOT EXISTS paper_figures("
                  "path TEXT PRIMARY KEY,"
                  "pages_json TEXT NOT NULL DEFAULT '[]',"
                  "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("图表缓存：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // 整篇翻译术语表（P1）：跨页术语一致性
    if (ok && !q.exec(QStringLiteral(
                  "CREATE TABLE IF NOT EXISTS paper_glossary("
                  "path TEXT PRIMARY KEY,"
                  "gloss_json TEXT NOT NULL DEFAULT '{}',"
                  "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("术语表：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // 文献批注 v2（2026-11-16 点击行框交互）：quote=行框文本、pos_json=点击处几何
    if (ok && !q.exec(QStringLiteral(
                  "CREATE TABLE IF NOT EXISTS paper_annotations("
                  "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                  "path TEXT NOT NULL,"
                  "page INTEGER NOT NULL,"
                  "quote TEXT NOT NULL DEFAULT '',"
                  "note TEXT NOT NULL DEFAULT '',"
                  "created_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("文献批注：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // v1→v2 迁移：补 pos_json 列（旧库 ALTER 报"列已存在"忽略，同 subtitle_text 惯例）
    if (ok) {
        QSqlQuery mig(db);
        mig.exec(QStringLiteral(
            "ALTER TABLE paper_annotations ADD COLUMN pos_json TEXT NOT NULL DEFAULT ''"));
    }
    // 内容总结成稿：云端生成后落库，随视频走（size/mtime 新鲜度与字幕成稿一致）
    if (ok && !q.exec(QStringLiteral(
                  "CREATE TABLE IF NOT EXISTS summary("
                  "path TEXT PRIMARY KEY,"
                  "summary_text TEXT NOT NULL DEFAULT '',"
                  "video_size INTEGER NOT NULL DEFAULT 0,"
                  "video_mtime INTEGER NOT NULL DEFAULT 0,"
                  "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(QStringLiteral("内容总结：建表失败：%1").arg(q.lastError().text()));
        ok = false;
    }
    // 旧库迁移：已有 subtitle_text 表补标记列（已存在时 ALTER 报错，忽略即可）。
    // recognized 列缺失 = “两级状态”功能上线前的旧表——旧行只会在成稿时刻写入
    //（识别完整/校对完/编辑），因此一次性补 recognized=1, complete=1，
    // 避免旧成稿被当成“未识别完整”而触发续接任务。迁移后新写入的行不受影响。
    // polished 列缺失 = 手动 AI 校对功能上线前的旧表——旧行保持 polished=0：
    // 这些旧成稿可能从未真正校对过，需要时由用户从「工具 → AI 优化字幕」手动补跑
    //（识别完成后不再自动校对）。
    if (ok) {
        bool hadRecognized = false;
        bool hadPolished = false;
        QSqlQuery pi(db);
        if (pi.exec(QStringLiteral("PRAGMA table_info(subtitle_text)"))) {
            while (pi.next()) {
                const QString col = pi.value(1).toString();
                if (col == QStringLiteral("recognized"))
                    hadRecognized = true;
                else if (col == QStringLiteral("polished"))
                    hadPolished = true;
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
        if (!hadPolished) {
            q.exec(QStringLiteral(
                "ALTER TABLE subtitle_text ADD COLUMN polished INTEGER NOT NULL DEFAULT 0"));
            Logger::instance().info(QStringLiteral(
                "字幕成稿：已补 polished 列（旧成稿标记为未校对，可按需手动 AI 优化）"));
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
        "SELECT path,video_size,video_mtime,model,cues_json,complete,recognized,polished "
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
        out->polished = q.value(7).toInt() != 0;
    }
    return true;
}

bool HistoryStore::setSubtitleText(const QString &path, qint64 videoSize, qint64 videoMtimeMs,
                                   const QString &model, const QString &cuesJson, bool complete,
                                   bool recognized, bool polished)
{
    if (!m_dbOk || path.isEmpty())
        return false;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO subtitle_text(path,video_size,video_mtime,model,cues_json,complete,recognized,polished,updated_at) "
        "VALUES(?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(path) DO UPDATE SET video_size=?, video_mtime=?, model=?, "
        "cues_json=?, complete=?, recognized=?, polished=?, updated_at=?"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(path);
    q.addBindValue(videoSize);
    q.addBindValue(videoMtimeMs);
    q.addBindValue(nz(model));
    q.addBindValue(nz(cuesJson));
    q.addBindValue(complete ? 1 : 0);
    q.addBindValue(recognized ? 1 : 0);
    q.addBindValue(polished ? 1 : 0);
    q.addBindValue(now);
    q.addBindValue(videoSize);
    q.addBindValue(videoMtimeMs);
    q.addBindValue(nz(model));
    q.addBindValue(nz(cuesJson));
    q.addBindValue(complete ? 1 : 0);
    q.addBindValue(recognized ? 1 : 0);
    q.addBindValue(polished ? 1 : 0);
    q.addBindValue(now);
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("字幕成稿：写入失败：%1").arg(q.lastError().text()));
        return false;
    }
    return true;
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

QString HistoryStore::clipsJsonFor(const QString &path) const
{
    if (!m_dbOk || path.isEmpty())
        return QString();
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("SELECT clips_json FROM clips WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return QString();
    return q.value(0).toString();
}

void HistoryStore::setClips(const QString &path, const QString &clipsJson)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO clips(path,clips_json,updated_at) VALUES(?,?,?) "
        "ON CONFLICT(path) DO UPDATE SET clips_json=?, updated_at=?"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(path);
    q.addBindValue(clipsJson);
    q.addBindValue(now);
    q.addBindValue(clipsJson);
    q.addBindValue(now);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("断点标签：写入失败：%1").arg(q.lastError().text()));
}

void HistoryStore::removeClips(const QString &path)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("DELETE FROM clips WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("断点标签：删除失败：%1").arg(q.lastError().text()));
}

// ---- 文献阅读状态卡 + 跨会话记忆（P0a-3）----

HistoryStore::PaperReading HistoryStore::readingFor(const QString &path) const
{
    PaperReading out;
    if (!m_dbOk || path.isEmpty())
        return out;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "SELECT status, progress_page, memory_json FROM paper_reading WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return out;
    out.status = q.value(0).toInt();
    out.progressPage = q.value(1).toInt();
    out.memoryJson = q.value(2).toString();
    return out;
}

void HistoryStore::setReadingProgress(const QString &path, int status, int progressPage)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    // upsert 保旧记忆：不存在则插空记忆；存在只更新状态与页（ON CONFLICT 不动 memory_json）
    q.prepare(QStringLiteral(
        "INSERT INTO paper_reading(path, status, progress_page, memory_json, updated_at) "
        "VALUES(?, ?, ?, '[]', ?) "
        "ON CONFLICT(path) DO UPDATE SET status=excluded.status, "
        "progress_page=excluded.progress_page, updated_at=excluded.updated_at"));
    q.addBindValue(path);
    q.addBindValue(status);
    q.addBindValue(progressPage);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec())
        Logger::instance().warn(
            QStringLiteral("阅读状态写入失败：%1").arg(q.lastError().text()));
}

void HistoryStore::appendPaperMemory(const QString &path, const QString &questionBrief)
{
    if (!m_dbOk || path.isEmpty() || questionBrief.trimmed().isEmpty())
        return;
    // 读旧 → 前插新摘要 → 截 5 条 → 写回（GUI 线程串行，无并发竞态）
    const PaperReading cur = readingFor(path);
    const QJsonDocument old = QJsonDocument::fromJson(cur.memoryJson.toUtf8());
    QJsonArray arr = old.isArray() ? old.array() : QJsonArray();
    arr.prepend(questionBrief.trimmed().left(120));
    while (arr.size() > 5)
        arr.removeAt(arr.size() - 1);
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO paper_reading(path, status, progress_page, memory_json, updated_at) "
        "VALUES(?, 1, 0, ?, ?) "
        "ON CONFLICT(path) DO UPDATE SET memory_json=excluded.memory_json, "
        "updated_at=excluded.updated_at"));
    q.addBindValue(path);
    q.addBindValue(QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec())
        Logger::instance().warn(
            QStringLiteral("阅读记忆写入失败：%1").arg(q.lastError().text()));
}

void HistoryStore::removeReading(const QString &path)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("DELETE FROM paper_reading WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("阅读状态删除失败：%1").arg(q.lastError().text()));
}

QVector<HistoryStore::PaperAnnotation> HistoryStore::annotationsFor(const QString &path) const
{
    QVector<PaperAnnotation> out;
    if (!m_dbOk || path.isEmpty())
        return out;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    // pos_json 用 COALESCE 兼容 ALTER 前的旧行（NULL→空串）
    q.prepare(QStringLiteral(
        "SELECT id, page, quote, note, COALESCE(pos_json,'') FROM paper_annotations "
        "WHERE path = ? ORDER BY created_at"));
    q.addBindValue(path);
    if (!q.exec())
        return out;
    while (q.next()) {
        PaperAnnotation a;
        a.id = q.value(0).toInt();
        a.page = q.value(1).toInt();
        a.quote = q.value(2).toString();
        a.note = q.value(3).toString();
        a.posJson = q.value(4).toString();
        out.append(a);
    }
    return out;
}

int HistoryStore::addPaperAnnotation(const QString &path, int page, const QString &quote,
                                     const QString &note, const QString &posJson)
{
    if (!m_dbOk || path.isEmpty())
        return -1;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO paper_annotations(path, page, quote, note, pos_json, created_at) "
        "VALUES(?, ?, ?, ?, ?, ?)"));
    q.addBindValue(path);
    q.addBindValue(page);
    q.addBindValue(quote);
    q.addBindValue(note);
    q.addBindValue(posJson);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec())
        return -1;
    return q.lastInsertId().toInt();
}

QString HistoryStore::paperFiguresFor(const QString &path) const
{
    if (!m_dbOk || path.isEmpty())
        return QStringLiteral("[]");
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("SELECT pages_json FROM paper_figures WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return QStringLiteral("[]");
    return q.value(0).toString();
}

void HistoryStore::setPaperFigures(const QString &path, const QString &pagesJson)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO paper_figures(path, pages_json, updated_at) VALUES(?, ?, ?) "
        "ON CONFLICT(path) DO UPDATE SET pages_json=excluded.pages_json, "
        "updated_at=excluded.updated_at"));
    q.addBindValue(path);
    q.addBindValue(pagesJson);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec())
        Logger::instance().warn(
            QStringLiteral("图表缓存写入失败：%1").arg(q.lastError().text()));
}

QString HistoryStore::paperGlossaryFor(const QString &path) const
{
    if (!m_dbOk || path.isEmpty())
        return QStringLiteral("{}");
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("SELECT gloss_json FROM paper_glossary WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return QStringLiteral("{}");
    return q.value(0).toString();
}

void HistoryStore::setPaperGlossary(const QString &path, const QString &glossJson)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO paper_glossary(path, gloss_json, updated_at) VALUES(?, ?, ?) "
        "ON CONFLICT(path) DO UPDATE SET gloss_json=excluded.gloss_json, "
        "updated_at=excluded.updated_at"));
    q.addBindValue(path);
    q.addBindValue(glossJson);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec())
        Logger::instance().warn(
            QStringLiteral("术语表写入失败：%1").arg(q.lastError().text()));
}

void HistoryStore::removePaperAnnotation(int id)
{
    if (!m_dbOk || id <= 0)
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("DELETE FROM paper_annotations WHERE id = ?"));
    q.addBindValue(id);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("批注删除失败：%1").arg(q.lastError().text()));
}

bool HistoryStore::summaryTextFor(const QString &path, QString *out, qint64 *outVideoSize,
                                  qint64 *outVideoMtime) const
{
    if (!m_dbOk || path.isEmpty())
        return false;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "SELECT summary_text, video_size, video_mtime FROM summary WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return false;
    if (out)
        *out = q.value(0).toString();
    if (outVideoSize)
        *outVideoSize = q.value(1).toLongLong();
    if (outVideoMtime)
        *outVideoMtime = q.value(2).toLongLong();
    return true;
}

void HistoryStore::setSummaryText(const QString &path, const QString &summaryText, qint64 videoSize,
                                  qint64 videoMtime)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral(
        "INSERT INTO summary(path,summary_text,video_size,video_mtime,updated_at) VALUES(?,?,?,?,?) "
        "ON CONFLICT(path) DO UPDATE SET summary_text=?, video_size=?, video_mtime=?, updated_at=?"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(path);
    q.addBindValue(nz(summaryText));
    q.addBindValue(videoSize);
    q.addBindValue(videoMtime);
    q.addBindValue(now);
    q.addBindValue(nz(summaryText));
    q.addBindValue(videoSize);
    q.addBindValue(videoMtime);
    q.addBindValue(now);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("内容总结：写入失败：%1").arg(q.lastError().text()));
}

void HistoryStore::removeSummary(const QString &path)
{
    if (!m_dbOk || path.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("history")));
    q.prepare(QStringLiteral("DELETE FROM summary WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("内容总结：删除失败：%1").arg(q.lastError().text()));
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