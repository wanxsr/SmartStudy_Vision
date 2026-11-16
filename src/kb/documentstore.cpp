#include "documentstore.h"

#include "cardstore.h"
#include "docassetstore.h"
#include "docexporter.h"
#include "framegrabber.h"
#include "historystore.h"
#include "knowledgestore.h"
#include "logger.h"
#include "mindmap.h"
#include "mindmapstore.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

namespace {

QSqlDatabase db()
{
    return QSqlDatabase::database(QStringLiteral("history"));
}

// 视频文件名（文档标题与时间戳链接共用）
QString videoNameOf(const QString &path)
{
    return QFileInfo(path).fileName();
}

// 旧容器枚举：某张表里出现过的全部视频路径（表不存在返回空）
QStringList legacyPaths(const QString &table, const QString &column)
{
    QStringList out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT DISTINCT %1 FROM %2 WHERE %1 != ''").arg(column, table));
    if (!q.exec())
        return out; // 表不存在/库不可用：静默（迁移调用方有门控）
    while (q.next())
        out << q.value(0).toString();
    return out;
}

} // namespace

DocumentStore::DocumentStore(QObject *parent)
    : QObject(parent)
{
    ensureDb();
}

DocumentStore &DocumentStore::instance()
{
    static DocumentStore s;
    return s;
}

bool DocumentStore::ensureDb() const
{
    if (m_dbOk) {
        const QSqlDatabase live = db();
        if (live.isValid() && live.isOpen())
            return true;
        m_dbOk = false;
    }
    HistoryStore::instance(); // 确保连接初始化
    const QSqlDatabase d = db();
    if (!d.isValid() || !d.isOpen()) {
        Logger::instance().warn(QStringLiteral("知识文档库：history 数据库不可用"));
        return false;
    }
    QSqlQuery q(d);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS documents("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "title TEXT NOT NULL,"
            "type TEXT NOT NULL,"
            "source_path TEXT NOT NULL DEFAULT '',"
            "body_md TEXT NOT NULL DEFAULT '',"
            "sources_json TEXT NOT NULL DEFAULT '{}',"
            "version INTEGER NOT NULL DEFAULT 1,"
            "updated_at INTEGER NOT NULL DEFAULT 0,"
            "UNIQUE(title, type, source_path))"))) {
        Logger::instance().warn(QStringLiteral("知识文档库：建表失败 — %1")
                                    .arg(q.lastError().text()));
        return false;
    }
    m_dbOk = true;
    return true;
}

int DocumentStore::upsertDocument(const QString &title, const QString &type,
                                  const QString &sourcePath, const QString &bodyMd,
                                  const QString &sourcesJson, bool skipIfExist)
{
    if (title.isEmpty() || type.isEmpty() || !ensureDb())
        return -1;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery q(db());
    if (skipIfExist) {
        // 迁移幂等路径：同键已存在即原样跳过（不覆盖用户/后续版本）
        q.prepare(QStringLiteral(
            "SELECT id FROM documents WHERE title = ? AND type = ? AND source_path = ?"));
        q.addBindValue(title);
        q.addBindValue(type);
        q.addBindValue(sourcePath);
        if (q.exec() && q.next())
            return q.value(0).toInt();
        q.prepare(QStringLiteral(
            "INSERT INTO documents(title, type, source_path, body_md, sources_json, "
            "version, updated_at) VALUES(?, ?, ?, ?, ?, 1, ?)"));
        q.addBindValue(title);
        q.addBindValue(type);
        q.addBindValue(sourcePath);
        q.addBindValue(bodyMd);
        q.addBindValue(sourcesJson);
        q.addBindValue(now);
        if (!q.exec()) {
            Logger::instance().warn(QStringLiteral("知识文档库：迁移写入失败 — %1")
                                        .arg(q.lastError().text()));
            return -1;
        }
        return q.lastInsertId().toInt();
    }
    q.prepare(QStringLiteral(
        "INSERT INTO documents(title, type, source_path, body_md, sources_json, version, "
        "updated_at) VALUES(?, ?, ?, ?, ?, 1, ?) "
        "ON CONFLICT(title, type, source_path) DO UPDATE SET "
        "body_md = excluded.body_md, sources_json = excluded.sources_json, "
        "version = documents.version + 1, updated_at = excluded.updated_at"));
    q.addBindValue(title);
    q.addBindValue(type);
    q.addBindValue(sourcePath);
    q.addBindValue(bodyMd);
    q.addBindValue(sourcesJson);
    q.addBindValue(now);
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("知识文档库：写入失败 — %1")
                                    .arg(q.lastError().text()));
        return -1;
    }
    int id = q.lastInsertId().toInt();
    if (id == 0) { // upsert 走更新分支时 lastInsertId 可能为 0：查回真实 id
        QSqlQuery back(db());
        back.prepare(QStringLiteral(
            "SELECT id FROM documents WHERE title = ? AND type = ? AND source_path = ?"));
        back.addBindValue(title);
        back.addBindValue(type);
        back.addBindValue(sourcePath);
        if (back.exec() && back.next())
            id = back.value(0).toInt();
    }
    emit changed();
    return id;
}

QVector<KnowledgeDocument> DocumentStore::allDocuments() const
{
    QVector<KnowledgeDocument> out;
    if (!ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT id, title, type, source_path, body_md, sources_json, version, updated_at "
        "FROM documents ORDER BY updated_at DESC"));
    if (!q.exec())
        return out;
    while (q.next()) {
        KnowledgeDocument d;
        d.id = q.value(0).toInt();
        d.title = q.value(1).toString();
        d.type = q.value(2).toString();
        d.sourcePath = q.value(3).toString();
        d.bodyMd = q.value(4).toString();
        d.sourcesJson = q.value(5).toString();
        d.version = q.value(6).toInt();
        d.updated = QDateTime::fromMSecsSinceEpoch(q.value(7).toLongLong());
        out.append(d);
    }
    return out;
}

QVector<KnowledgeDocument> DocumentStore::documentsByType(const QString &type) const
{
    QVector<KnowledgeDocument> all = allDocuments();
    QVector<KnowledgeDocument> out;
    for (const KnowledgeDocument &d : all)
        if (d.type == type)
            out.append(d);
    return out;
}

KnowledgeDocument DocumentStore::documentById(int id) const
{
    KnowledgeDocument d;
    if (id <= 0 || !ensureDb())
        return d;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT id, title, type, source_path, body_md, sources_json, version, updated_at "
        "FROM documents WHERE id = ?"));
    q.addBindValue(id);
    if (!q.exec() || !q.next())
        return d;
    d.id = q.value(0).toInt();
    d.title = q.value(1).toString();
    d.type = q.value(2).toString();
    d.sourcePath = q.value(3).toString();
    d.bodyMd = q.value(4).toString();
    d.sourcesJson = q.value(5).toString();
    d.version = q.value(6).toInt();
    d.updated = QDateTime::fromMSecsSinceEpoch(q.value(7).toLongLong());
    return d;
}

int DocumentStore::documentCount() const
{
    if (!ensureDb())
        return 0;
    QSqlQuery q(db());
    if (!q.exec(QStringLiteral("SELECT COUNT(*) FROM documents")) || !q.next())
        return 0;
    return q.value(0).toInt();
}

bool DocumentStore::removeDocument(int id)
{
    if (id <= 0 || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM documents WHERE id = ?"));
    q.addBindValue(id);
    if (!q.exec() || q.numRowsAffected() <= 0)
        return false;
    emit changed();
    return true;
}

bool DocumentStore::updateBody(int id, const QString &bodyMd)
{
    if (id <= 0 || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "UPDATE documents SET body_md = ?, version = version + 1, updated_at = ? "
        "WHERE id = ?"));
    q.addBindValue(bodyMd);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    q.addBindValue(id);
    if (!q.exec() || q.numRowsAffected() <= 0)
        return false;
    emit changed();
    return true;
}

// ---- 视频派生文档刷新 + 一次性迁移 ----

int DocumentStore::refreshDerivedDocumentsFor(const QString &videoPath)
{
    if (videoPath.isEmpty() || !ensureDb())
        return 0;
    const QString name = videoNameOf(videoPath);
    int written = 0;
    const auto put = [this, &written, &videoPath](const QString &title, const QString &type,
                                                  const QString &body, const QString &json) {
        if (!body.trimmed().isEmpty()) {
            if (upsertDocument(title, type, videoPath, body, json) > 0)
                ++written;
        }
    };

    // 1) 内容总结（HistoryStore 带视频指纹，此处原样搬运并保留指纹于 sources_json）
    {
        qint64 size = 0, mtime = 0;
        QString text;
        if (HistoryStore::instance().summaryTextFor(videoPath, &text, &size, &mtime)
            && !text.trimmed().isEmpty()) {
            const QString json = QString::fromUtf8(
                QJsonDocument(QJsonObject{
                    { QStringLiteral("video_size"), double(size) },
                    { QStringLiteral("video_mtime"), double(mtime) },
                }).toJson(QJsonDocument::Compact));
            put(QStringLiteral("《%1》· 内容总结").arg(name), QStringLiteral("summary"),
                text, json);
        }
    }

    // 2) 知识卡片聚合（Segment+Breakpoint；Overview 手工载体卡不迁）
    {
        const QVector<KnowledgeCard> cards = CardStore::instance().cardsFor(videoPath);
        QStringList sections;
        for (const KnowledgeCard &c : cards) {
            if (c.type == KnowledgeCard::Overview)
                continue;
            const QString sec = DocExport::cardToMarkdown(c, name);
            if (!sec.trimmed().isEmpty())
                sections << sec;
        }
        if (!sections.isEmpty())
            put(QStringLiteral("《%1》· 知识卡片").arg(name), QStringLiteral("card"),
                QStringLiteral("## 知识卡片\n\n") + sections.join(QStringLiteral("\n")),
                QStringLiteral("{}"));
    }

    // 3) 知识点索引聚合（保留 term/aliases 行——答疑词面检索可继续命中）
    {
        QStringList lines;
        for (const KnowledgePoint &p : KnowledgeStore::instance().pointsFor(videoPath))
            lines << DocExport::pointToMarkdown(p, name);
        if (!lines.isEmpty())
            put(QStringLiteral("《%1》· 知识点索引").arg(name), QStringLiteral("point_index"),
                QStringLiteral("## 知识点索引\n\n") + lines.join(QStringLiteral("\n")),
                QStringLiteral("{}"));
    }

    // 4) 知识地图（树 → 缩进大纲；src_hash 存 sources_json 供过时检测）
    {
        MindMap::Node root;
        QString srcHash;
        if (MindMapStore::instance().get(videoPath, &root, &srcHash)
            && MindMap::nodeCount(root) > 1) {
            QStringList lines;
            DocExport::appendOutlineLines(root, 0, &lines, name);
            const QString json = QString::fromUtf8(
                QJsonDocument(QJsonObject{
                    { QStringLiteral("src_hash"), srcHash },
                }).toJson(QJsonDocument::Compact));
            put(QStringLiteral("《%1》· 知识地图").arg(name), QStringLiteral("mindmap"),
                QStringLiteral("## 知识地图\n\n") + lines.join(QStringLiteral("\n")),
                json);
        }
    }

    // 5) 关键画面 + 6) 自测题
    {
        QVector<KeyframeItem> kf;
        if (DocAssetStore::instance().getKeyframes(videoPath, &kf) && !kf.isEmpty()) {
            const QString body = DocExport::keyframesToMd(kf, name);
            if (!body.trimmed().isEmpty())
                put(QStringLiteral("《%1》· 关键画面").arg(name), QStringLiteral("keyframes"),
                    body, QStringLiteral("{}"));
        }
        QVector<QuizItem> quiz;
        if (DocAssetStore::instance().getQuiz(videoPath, &quiz) && !quiz.isEmpty()) {
            const QString body = DocExport::quizToMd(quiz);
            if (!body.trimmed().isEmpty())
                put(QStringLiteral("《%1》· 自测题").arg(name), QStringLiteral("quiz"),
                    body, QStringLiteral("{}"));
        }
    }
    if (written > 0)
        emit changed();
    return written;
}

void DocumentStore::migrateLegacyIfNeeded()
{
    QSettings s;
    if (s.value(QStringLiteral("doc/migratedV1"), false).toBool())
        return;
    if (!ensureDb())
        return;

    // 全新安装（无任何旧表）也直接打标记，避免每次启动空扫
    const QStringList legacyTables = { QStringLiteral("summary"),
                                       QStringLiteral("knowledge_card"),
                                       QStringLiteral("knowledge_point"),
                                       QStringLiteral("mindmap"),
                                       QStringLiteral("doc_assets") };
    bool anyTable = false;
    for (const QString &t : legacyTables) {
        QSqlQuery q(db());
        q.prepare(QStringLiteral(
            "SELECT name FROM sqlite_master WHERE type = 'table' AND name = ?"));
        q.addBindValue(t);
        if (q.exec() && q.next()) {
            anyTable = true;
            break;
        }
    }
    s.setValue(QStringLiteral("doc/migratedV1"), true);
    if (!anyTable) {
        Logger::instance().info(QStringLiteral("知识文档：无旧知识容器，跳过迁移"));
        return;
    }

    // 派生文档统一刷新路径 = 迁移路径（同一组装实现，DocExport 纯函数）
    QStringList paths;
    for (const QString &t : legacyTables) {
        const QString col = t == QStringLiteral("doc_assets") ? QStringLiteral("path")
                                                              : QStringLiteral("path");
        for (const QString &p : legacyPaths(t, col))
            if (!paths.contains(p))
                paths << p;
    }
    int total = 0;
    for (const QString &p : paths)
        total += refreshDerivedDocumentsFor(p);

    // 旧答疑卡聚合 → qa_note（逐视频一篇；Qa 卡属对话产物，不与知识卡片混排）
    {
        QSqlQuery q(db());
        if (q.exec(QStringLiteral(
                "SELECT path, title, summary FROM knowledge_card WHERE type = 1 "
                "ORDER BY path, updated_at"))) {
            QHash<QString, QStringList> byPath;
            while (q.next()) {
                const QString path = q.value(0).toString();
                const QString title = q.value(1).toString();
                const QString answer = q.value(2).toString();
                if (path.isEmpty() || answer.trimmed().isEmpty())
                    continue;
                byPath[path] << QStringLiteral("### %1\n\n%2\n")
                                    .arg(title, answer.trimmed());
            }
            for (auto it = byPath.cbegin(); it != byPath.cend(); ++it) {
                const QString body = QStringLiteral("## 问答记录\n\n")
                                     + it.value().join(QStringLiteral("\n"));
                if (upsertDocument(QStringLiteral("《%1》· 问答笔记")
                                       .arg(videoNameOf(it.key())),
                                   QStringLiteral("qa_note"), it.key(), body,
                                   QStringLiteral("{}"), true) > 0)
                    ++total;
            }
        }
    }
    Logger::instance().info(QStringLiteral("知识文档迁移完成：覆盖 %1 个来源、写入 %2 篇文档")
                                .arg(paths.size())
                                .arg(total));
    emit changed();
}
