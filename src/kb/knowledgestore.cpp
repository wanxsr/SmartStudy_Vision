#include "knowledgestore.h"

#include "historystore.h"
#include "logger.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>
#include <algorithm>

namespace {

constexpr int kSnippetCap = 200; // 出处片段入库上限（控库大小；检索只需定位）
constexpr int kTermCap = 60;     // 知识点名/别名上限（防模型整段输出）
constexpr int kAliasCap = 8;     // 每个知识点的别名条数上限
constexpr int kFetchCap = 500;   // 检索粗筛上限（再由调用方按 score 取前 N）

QSqlDatabase db()
{
    return QSqlDatabase::database(QStringLiteral("history"));
}

// LIKE 模式串：转义 % _ \，配合 ESCAPE '\' 使用（检索词来自模型输出，可能含通配符）
QString likePattern(const QString &term)
{
    QString esc;
    esc.reserve(term.size() + 2);
    for (const QChar c : term) {
        if (c == QLatin1Char('\\') || c == QLatin1Char('%') || c == QLatin1Char('_'))
            esc += QLatin1Char('\\');
        esc += c;
    }
    return QLatin1Char('%') + esc + QLatin1Char('%');
}

// null QString 绑定 QSqlQuery 会变 SQL NULL，撞 NOT NULL 约束（DEFAULT '' 只对"省略列"
// 生效，显式绑定 NULL 仍报错）——所有 NOT NULL 文本列统一收敛成空串。
// 这不是理论问题：知识点多来自"总结行"（无时间戳 → snippetNear 返回 null），
// 曾导致 knowledge_point 每次写入全部失败、知识文档长期缺「知识点索引」一节。
QString nz(const QString &s)
{
    return s.isNull() ? QString(QStringLiteral("")) : s;
}

// 去空白 + 保证非 null（路径只过 nz：文件名前后的空格可能是有意义的）
QString nzt(const QString &s)
{
    return nz(s.trimmed());
}

QString aliasesToJson(const QStringList &aliases)
{
    return QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(aliases)).toJson(QJsonDocument::Compact));
}

QStringList aliasesFromJson(const QString &json)
{
    QStringList out;
    const QJsonArray arr = QJsonDocument::fromJson(json.toUtf8()).array();
    for (const QJsonValue &v : arr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty())
            out << s;
    }
    return out;
}

// 模型输出的边界收紧：term/别名截断、别名去重限量、片段截断
KnowledgePoint normalized(const KnowledgePoint &in, const QString &path)
{
    KnowledgePoint p;
    p.path = nz(path);
    p.term = nzt(in.term).left(kTermCap);
    p.startMs = in.startMs;
    p.snippet = nzt(in.snippet).left(kSnippetCap);
    p.source = nzt(in.source).left(kTermCap);
    for (const QString &a : in.aliases) {
        const QString s = nzt(a).left(kTermCap);
        if (!s.isEmpty() && s != p.term && !p.aliases.contains(s))
            p.aliases << s;
        if (p.aliases.size() >= kAliasCap)
            break;
    }
    return p;
}

// 行 → 结构体（列序固定：path,term,aliases,start_ms,snippet,source,id）
KnowledgePoint readPoint(QSqlQuery &q)
{
    KnowledgePoint p;
    p.path = q.value(0).toString();
    p.term = q.value(1).toString();
    p.aliases = aliasesFromJson(q.value(2).toString());
    p.startMs = q.value(3).toLongLong();
    p.snippet = q.value(4).toString();
    p.source = q.value(5).toString();
    p.id = q.value(6).toInt();
    return p;
}

} // namespace

KnowledgeStore &KnowledgeStore::instance()
{
    static KnowledgeStore s;
    return s;
}

KnowledgeStore::KnowledgeStore(QObject *parent)
    : QObject(parent)
{
    ensureDb();
}

bool KnowledgeStore::ensureDb() const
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
        Logger::instance().error(QStringLiteral("知识点库：数据库连接不可用"));
        return false;
    }

    QSqlQuery q(d);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS knowledge_point("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "path TEXT NOT NULL,"
            "term TEXT NOT NULL,"
            "aliases TEXT NOT NULL DEFAULT '[]',"
            "start_ms INTEGER NOT NULL DEFAULT 0,"
            "snippet TEXT NOT NULL DEFAULT '',"
            "source TEXT NOT NULL DEFAULT '',"
            "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(
            QStringLiteral("知识点库：建表失败：%1").arg(q.lastError().text()));
        return false;
    }
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_kp_path ON knowledge_point(path)"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_kp_term ON knowledge_point(term)"));
    m_dbOk = true;
    return true;
}

int KnowledgeStore::replaceFor(const QString &path, const QVector<KnowledgePoint> &points)
{
    if (path.isEmpty() || !ensureDb())
        return -1;

    // 按 term 去重（保留首次出现），空 term 丢弃
    QVector<KnowledgePoint> unique;
    QSet<QString> seen;
    for (const KnowledgePoint &raw : points) {
        const KnowledgePoint p = normalized(raw, path);
        if (p.term.isEmpty() || seen.contains(p.term))
            continue;
        seen.insert(p.term);
        unique << p;
    }

    QSqlDatabase d = db();
    if (!d.transaction()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：开启事务失败：%1").arg(d.lastError().text()));
        return -1;
    }

    QSqlQuery del(d);
    del.prepare(QStringLiteral("DELETE FROM knowledge_point WHERE path = ?"));
    del.addBindValue(path);
    if (!del.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：清理旧记录失败：%1").arg(del.lastError().text()));
        d.rollback();
        return -1;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    int written = 0;
    for (const KnowledgePoint &p : unique) {
        QSqlQuery ins(d);
        ins.prepare(QStringLiteral(
            "INSERT INTO knowledge_point(path,term,aliases,start_ms,snippet,source,updated_at) "
            "VALUES(?,?,?,?,?,?,?)"));
        ins.addBindValue(p.path);
        ins.addBindValue(p.term);
        ins.addBindValue(aliasesToJson(p.aliases));
        ins.addBindValue(p.startMs);
        ins.addBindValue(p.snippet);
        ins.addBindValue(p.source);
        ins.addBindValue(now);
        if (ins.exec())
            ++written;
        else
            Logger::instance().warn(
                QStringLiteral("知识点库：写入「%1」失败：%2").arg(p.term, ins.lastError().text()));
    }

    // 全部写入失败（如 NOT NULL/磁盘/约束错误）：回滚，保留删除前的旧记录——
    // 否则"抽取成功但 0 条入库"会静默清空该视频知识点，文档随之少一节。
    if (!unique.isEmpty() && written == 0) {
        Logger::instance().warn(
            QStringLiteral("知识点库：%1 条全部写入失败，已回滚保留旧记录").arg(unique.size()));
        d.rollback();
        return -1;
    }

    if (!d.commit()) {
        Logger::instance().warn(QStringLiteral("知识点库：提交失败：%1").arg(d.lastError().text()));
        d.rollback();
        return -1;
    }
    if (written > 0)
        emit changed();
    return written;
}

int KnowledgeStore::replaceSourceFor(const QString &path, const QString &source,
                                     const QVector<KnowledgePoint> &points)
{
    if (path.isEmpty() || !ensureDb())
        return -1;

    QVector<KnowledgePoint> unique;
    QSet<QString> seen;
    for (const KnowledgePoint &raw : points) {
        const KnowledgePoint p = normalized(raw, path);
        if (p.term.isEmpty() || seen.contains(p.term))
            continue;
        seen.insert(p.term);
        unique << p;
    }
    const QString src = nz(source);

    QSqlDatabase d = db();
    if (!d.transaction()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：开启事务失败：%1").arg(d.lastError().text()));
        return -1;
    }

    // 只清同来源的旧行（与卡片管线对接：概念卡刷新不碰"抽取知识点"的结果）
    QSqlQuery del(d);
    del.prepare(QStringLiteral("DELETE FROM knowledge_point WHERE path = ? AND source = ?"));
    del.addBindValue(path);
    del.addBindValue(src);
    if (!del.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：清理旧记录失败：%1").arg(del.lastError().text()));
        d.rollback();
        return -1;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    int written = 0;
    for (const KnowledgePoint &p : unique) {
        QSqlQuery ins(d);
        ins.prepare(QStringLiteral(
            "INSERT INTO knowledge_point(path,term,aliases,start_ms,snippet,source,updated_at) "
            "VALUES(?,?,?,?,?,?,?)"));
        ins.addBindValue(p.path);
        ins.addBindValue(p.term);
        ins.addBindValue(aliasesToJson(p.aliases));
        ins.addBindValue(p.startMs);
        ins.addBindValue(p.snippet);
        ins.addBindValue(src);
        ins.addBindValue(now);
        if (ins.exec())
            ++written;
    }

    if (!unique.isEmpty() && written == 0) {
        Logger::instance().warn(
            QStringLiteral("知识点库：来源「%1」共 %2 条全部写入失败，已回滚")
                .arg(src)
                .arg(unique.size()));
        d.rollback();
        return -1;
    }

    if (!d.commit()) {
        Logger::instance().warn(QStringLiteral("知识点库：提交失败：%1").arg(d.lastError().text()));
        d.rollback();
        return -1;
    }
    if (written > 0)
        emit changed();
    return written;
}

void KnowledgeStore::removeFor(const QString &path)
{
    if (path.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM knowledge_point WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("知识点库：删除失败：%1").arg(q.lastError().text()));
        return;
    }
    if (q.numRowsAffected() > 0)
        emit changed();
}

int KnowledgeStore::countFor(const QString &path) const
{
    if (path.isEmpty() || !ensureDb())
        return 0;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT COUNT(*) FROM knowledge_point WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return 0;
    return q.value(0).toInt();
}

QVector<KnowledgePoint> KnowledgeStore::pointsFor(const QString &path) const
{
    QVector<KnowledgePoint> out;
    if (path.isEmpty() || !ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT path,term,aliases,start_ms,snippet,source,id FROM knowledge_point "
        "WHERE path = ? "
        "ORDER BY CASE WHEN start_ms > 0 THEN 0 ELSE 1 END, start_ms, id"));
    q.addBindValue(path);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：读取视频条目失败：%1").arg(q.lastError().text()));
        return out;
    }
    while (q.next())
        out << readPoint(q);
    return out;
}

QVector<KnowledgePoint> KnowledgeStore::all() const
{
    QVector<KnowledgePoint> out;
    if (!ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT path,term,aliases,start_ms,snippet,source,id FROM knowledge_point "
        "ORDER BY path,start_ms"));
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("知识点库：全量读取失败：%1").arg(q.lastError().text()));
        return out;
    }
    while (q.next())
        out << readPoint(q);
    return out;
}

// ---- 单条手动管理（知识中心「知识点」面板）----

int KnowledgeStore::addPoint(KnowledgePoint *p)
{
    if (!p || p->path.isEmpty() || !ensureDb())
        return -1;
    const KnowledgePoint n = normalized(*p, p->path);
    if (n.term.isEmpty())
        return -1;
    QSqlQuery dup(db());
    dup.prepare(QStringLiteral("SELECT 1 FROM knowledge_point WHERE path = ? AND term = ?"));
    dup.addBindValue(n.path);
    dup.addBindValue(n.term);
    if (dup.exec() && dup.next())
        return -1; // 同视频已有同名知识点（与整批替换的 term 去重规则一致）

    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT INTO knowledge_point(path,term,aliases,start_ms,snippet,source,updated_at) "
        "VALUES(?,?,?,?,?,?,?)"));
    q.addBindValue(n.path);
    q.addBindValue(n.term);
    q.addBindValue(aliasesToJson(n.aliases));
    q.addBindValue(n.startMs);
    q.addBindValue(n.snippet);
    q.addBindValue(n.source);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：新增「%1」失败：%2").arg(n.term, q.lastError().text()));
        return -1;
    }
    *p = n;
    p->id = q.lastInsertId().toInt();
    emit changed();
    return p->id;
}

bool KnowledgeStore::updatePoint(const KnowledgePoint &p)
{
    if (p.id <= 0 || !ensureDb())
        return false;
    const KnowledgePoint n = normalized(p, p.path);
    if (n.term.isEmpty())
        return false;
    QSqlQuery dup(db());
    dup.prepare(
        QStringLiteral("SELECT 1 FROM knowledge_point WHERE path = ? AND term = ? AND id <> ?"));
    dup.addBindValue(n.path);
    dup.addBindValue(n.term);
    dup.addBindValue(p.id);
    if (dup.exec() && dup.next())
        return false; // 改名撞了同视频的其他条目

    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "UPDATE knowledge_point SET term=?, aliases=?, start_ms=?, snippet=?, updated_at=? "
        "WHERE id=?"));
    q.addBindValue(n.term);
    q.addBindValue(aliasesToJson(n.aliases));
    q.addBindValue(n.startMs);
    q.addBindValue(n.snippet);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    q.addBindValue(p.id);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：更新「%1」失败：%2").arg(n.term, q.lastError().text()));
        return false;
    }
    emit changed();
    return true;
}

bool KnowledgeStore::removePoint(int id)
{
    if (id <= 0 || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM knowledge_point WHERE id = ?"));
    q.addBindValue(id);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识点库：删除条目失败：%1").arg(q.lastError().text()));
        return false;
    }
    if (q.numRowsAffected() > 0)
        emit changed();
    return true;
}

QVector<KnowledgeHit> KnowledgeStore::search(const QStringList &terms, int limit) const
{    QVector<KnowledgeHit> out;
    if (limit <= 0 || !ensureDb())
        return out;

    QStringList wanted;
    for (const QString &t : terms) {
        const QString s = t.trimmed().left(kTermCap);
        if (!s.isEmpty() && !wanted.contains(s))
            wanted << s;
    }
    if (wanted.isEmpty())
        return out;

    // WHERE 子句只由固定列名拼成，检索词一律走绑定（无注入面）
    QStringList clauses;
    QVariantList binds;
    for (const QString &t : wanted) {
        const QString like = likePattern(t);
        for (const char *col : {"term", "aliases", "snippet"}) {
            clauses << QStringLiteral("%1 LIKE ? ESCAPE '\\'").arg(QLatin1String(col));
            binds << like;
        }
    }

    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT path,term,aliases,start_ms,snippet,source,id "
                             "FROM knowledge_point WHERE %1 LIMIT %2")
                  .arg(clauses.join(QStringLiteral(" OR ")))
                  .arg(kFetchCap));
    for (const QVariant &b : binds)
        q.addBindValue(b);
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("知识点库：检索失败：%1").arg(q.lastError().text()));
        return out;
    }

    while (q.next()) {
        KnowledgeHit hit;
        hit.point.path = q.value(0).toString();
        hit.point.term = q.value(1).toString();
        const QString aliasesJson = q.value(2).toString();
        hit.point.aliases = aliasesFromJson(aliasesJson);
        hit.point.startMs = q.value(3).toLongLong();
        hit.point.snippet = q.value(4).toString();
        hit.point.source = q.value(5).toString();
        hit.point.id = q.value(6).toInt();

        for (const QString &t : wanted) {
            int w = 0;
            if (hit.point.term.contains(t, Qt::CaseInsensitive))
                w = 3;
            else if (aliasesJson.contains(t, Qt::CaseInsensitive))
                w = 2;
            else if (hit.point.snippet.contains(t, Qt::CaseInsensitive))
                w = 1;
            if (w > 0) {
                hit.matched << t;
                hit.score += w;
            }
        }
        if (hit.score > 0)
            out << hit;
    }

    std::sort(out.begin(), out.end(),
              [](const KnowledgeHit &a, const KnowledgeHit &b) {
                  if (a.score != b.score)
                      return a.score > b.score;
                  if (a.point.path != b.point.path)
                      return a.point.path < b.point.path;
                  return a.point.startMs < b.point.startMs;
              });
    if (out.size() > limit)
        out.resize(limit);
    return out;
}
