#include "mindmapstore.h"

#include "historystore.h"
#include "logger.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

// ===== MindMapStore 实现（建表/读写模式与 KnowledgeStore 一致）=====

namespace {

QSqlDatabase db()
{
    return QSqlDatabase::database(QStringLiteral("history"));
}

} // namespace

MindMapStore &MindMapStore::instance()
{
    static MindMapStore s;
    return s;
}

MindMapStore::MindMapStore(QObject *parent)
    : QObject(parent)
{
    ensureDb();
}

bool MindMapStore::ensureDb() const
{
    if (m_dbOk) {
        const QSqlDatabase live = db();
        if (live.isValid() && live.isOpen())
            return true;
        m_dbOk = false; // 连接已被 HistoryStore::shutdown() 关闭
    }
    // 与观看历史同库（history.db），连接由 HistoryStore 持有——先确保它已初始化
    HistoryStore::instance();
    const QSqlDatabase d = db();
    if (!d.isValid() || !d.isOpen()) {
        Logger::instance().error(QStringLiteral("思维导图库：数据库连接不可用"));
        return false;
    }
    QSqlQuery q(d);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS mindmap("
            "path TEXT PRIMARY KEY,"
            "root_json TEXT NOT NULL,"
            "src_hash TEXT NOT NULL DEFAULT '',"
            "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(
            QStringLiteral("思维导图库：建表失败：%1").arg(q.lastError().text()));
        return false;
    }
    m_dbOk = true;
    return true;
}

bool MindMapStore::set(const QString &path, const MindMap::Node &root, const QString &srcHash)
{
    if (path.isEmpty() || root.title.isEmpty() || !ensureDb())
        return false;
    const QString json = QString::fromUtf8(
        QJsonDocument(MindMap::toJson(root)).toJson(QJsonDocument::Compact));
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO mindmap(path,root_json,src_hash,updated_at) VALUES(?,?,?,?)"));
    q.addBindValue(path);
    q.addBindValue(json);
    q.addBindValue(srcHash);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("思维导图库：写入失败：%1").arg(q.lastError().text()));
        return false;
    }
    emit changed(path);
    return true;
}

bool MindMapStore::get(const QString &path, MindMap::Node *root, QString *srcHash) const
{
    if (path.isEmpty() || !root || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT root_json,src_hash FROM mindmap WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(q.value(0).toString().toUtf8());
    if (!doc.isObject() || !MindMap::fromJson(doc.object(), root))
        return false;
    if (srcHash)
        *srcHash = q.value(1).toString();
    return true;
}

void MindMapStore::removeFor(const QString &path)
{
    if (path.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM mindmap WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("思维导图库：删除失败：%1").arg(q.lastError().text()));
        return;
    }
    if (q.numRowsAffected() > 0)
        emit changed(path);
}
