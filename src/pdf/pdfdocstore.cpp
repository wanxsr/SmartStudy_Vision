#include "pdfdocstore.h"

#include "historystore.h"
#include "logger.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

namespace {

QSqlDatabase db()
{
    return QSqlDatabase::database(QStringLiteral("history"));
}

} // namespace

PdfDocStore::PdfDocStore(QObject *parent)
    : QObject(parent)
{
    ensureDb();
}

PdfDocStore &PdfDocStore::instance()
{
    static PdfDocStore s;
    return s;
}

bool PdfDocStore::ensureDb() const
{
    if (m_dbOk) {
        const QSqlDatabase live = db();
        if (live.isValid() && live.isOpen())
            return true;
        m_dbOk = false; // 连接已被 HistoryStore::shutdown() 关闭
    }
    HistoryStore::instance(); // 确保连接初始化
    const QSqlDatabase d = db();
    if (!d.isValid() || !d.isOpen()) {
        Logger::instance().warn(QStringLiteral("PDF 库：history 数据库不可用"));
        return false;
    }
    QSqlQuery q(d);
    // 逐页文本：指纹（size/mtime）随行存储——查询时与文件现值比对，不符即作废
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS pdf_docs("
            "path TEXT NOT NULL,"
            "page INTEGER NOT NULL,"
            "pdf_size INTEGER NOT NULL DEFAULT 0,"
            "pdf_mtime INTEGER NOT NULL DEFAULT 0,"
            "page_text TEXT NOT NULL DEFAULT '',"
            "ocr INTEGER NOT NULL DEFAULT 0,"
            "updated_at INTEGER NOT NULL DEFAULT 0,"
            "PRIMARY KEY(path, page))"))) {
        Logger::instance().warn(QStringLiteral("PDF 库：pdf_docs 建表失败 — %1")
                                    .arg(q.lastError().text()));
        return false;
    }
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS page_blocks("
            "path TEXT NOT NULL,"
            "page INTEGER NOT NULL,"
            "box_no INTEGER NOT NULL,"
            "line_no INTEGER NOT NULL DEFAULT 0,"
            "line_text TEXT NOT NULL DEFAULT '',"
            "match_status TEXT NOT NULL DEFAULT 'unmatched',"
            "bbox_json TEXT NOT NULL DEFAULT '[]',"
            "block_kind TEXT NOT NULL DEFAULT 'text',"
            "pdf_size INTEGER NOT NULL DEFAULT 0,"
            "pdf_mtime INTEGER NOT NULL DEFAULT 0,"
            "updated_at INTEGER NOT NULL DEFAULT 0,"
            "PRIMARY KEY(path, page, box_no))"))) {
        Logger::instance().warn(QStringLiteral("PDF 库：page_blocks 建表失败 — %1")
                                    .arg(q.lastError().text()));
        return false;
    }
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS pdf_links("
            "video_path TEXT NOT NULL,"
            "pdf_path TEXT NOT NULL,"
            "added_at INTEGER NOT NULL DEFAULT 0,"
            "PRIMARY KEY(video_path, pdf_path))"))) {
        Logger::instance().warn(QStringLiteral("PDF 库：pdf_links 建表失败 — %1")
                                    .arg(q.lastError().text()));
        return false;
    }
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS pdf_align("
            "video_path TEXT NOT NULL,"
            "pdf_path TEXT NOT NULL,"
            "start_ms INTEGER NOT NULL,"
            "end_ms INTEGER NOT NULL DEFAULT 0,"
            "page INTEGER NOT NULL DEFAULT 0,"
            "updated_at INTEGER NOT NULL DEFAULT 0,"
            "PRIMARY KEY(video_path, pdf_path, start_ms))"))) {
        Logger::instance().warn(QStringLiteral("PDF 库：pdf_align 建表失败 — %1")
                                    .arg(q.lastError().text()));
        return false;
    }
    m_dbOk = true;
    return true;
}

bool PdfDocStore::replacePages(const QString &pdfPath, qint64 pdfSize, qint64 pdfMtimeMs,
                               const QVector<PdfPageText> &pages)
{
    if (pdfPath.isEmpty() || !ensureDb())
        return false;
    // 整份替换：先删旧页与旧行框（级联，防新旧行框混在一起）再整批插入（同一事务，防半份解析被读到）
    QSqlDatabase d = db();
    d.transaction();
    QSqlQuery q(d);
    q.prepare(QStringLiteral("DELETE FROM pdf_docs WHERE path = ?"));
    q.addBindValue(pdfPath);
    if (!q.exec()) {
        d.rollback();
        Logger::instance().warn(QStringLiteral("PDF 库：清旧页失败 — %1").arg(q.lastError().text()));
        return false;
    }
    q.prepare(QStringLiteral("DELETE FROM page_blocks WHERE path = ?"));
    q.addBindValue(pdfPath);
    if (!q.exec()) {
        d.rollback();
        Logger::instance().warn(QStringLiteral("PDF 库：清旧行框失败 — %1").arg(q.lastError().text()));
        return false;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.prepare(QStringLiteral(
        "INSERT INTO pdf_docs(path, page, pdf_size, pdf_mtime, page_text, ocr, updated_at) "
        "VALUES(?, ?, ?, ?, ?, ?, ?)"));
    for (const PdfPageText &p : pages) {
        q.addBindValue(pdfPath);
        q.addBindValue(p.page);
        q.addBindValue(pdfSize);
        q.addBindValue(pdfMtimeMs);
        // null QString 绑定为 SQL NULL 会违反 NOT NULL 约束（探针实测）——归一空串
        q.addBindValue(p.text.isNull() ? QString(QStringLiteral("")) : p.text);
        q.addBindValue(p.ocr ? 1 : 0);
        q.addBindValue(now);
        if (!q.exec()) {
            d.rollback();
            Logger::instance().warn(QStringLiteral("PDF 库：写入第 %1 页失败 — %2")
                                        .arg(p.page)
                                        .arg(q.lastError().text()));
            return false;
        }
    }
    d.commit();
    ftsReplacePath(pdfPath, pages); // 全文索引整份重建（FTS5 就绪时）
    emit pdfChanged(pdfPath);
    return true;
}

void PdfDocStore::ftsReplacePath(const QString &path, const QVector<PdfPageText> &pages)
{
    ensureFts();
    if (!m_ftsOk)
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM paper_fts WHERE path = ?"));
    q.addBindValue(path);
    q.exec();
    if (pages.isEmpty())
        return;
    q.prepare(QStringLiteral("INSERT INTO paper_fts(path, page, text) VALUES(?, ?, ?)"));
    for (const PdfPageText &p : pages) {
        q.addBindValue(path);
        q.addBindValue(p.page);
        q.addBindValue(p.text);
        q.exec();
    }
}

QVector<PdfPageText> PdfDocStore::pagesFor(const QString &pdfPath) const
{
    QVector<PdfPageText> out;
    if (pdfPath.isEmpty() || !ensureDb())
        return out;
    // 新鲜度：与磁盘上文件当前指纹比对（该函数是问答/查看器的读取主入口，
    // 过期解析就地作废删除——同 SubtitleCache::tryLoad 的"不符即删"语义）
    const QFileInfo fi(pdfPath);
    if (!fi.exists())
        return out;
    const qint64 size = fi.size();
    const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT page, pdf_size, pdf_mtime, page_text, ocr FROM pdf_docs "
        "WHERE path = ? ORDER BY page"));
    q.addBindValue(pdfPath);
    if (!q.exec())
        return out;
    bool stale = false;
    while (q.next()) {
        if (q.value(1).toLongLong() != size || q.value(2).toLongLong() != mtime) {
            stale = true;
            break;
        }
        PdfPageText p;
        p.page = q.value(0).toInt();
        p.text = q.value(3).toString();
        p.ocr = q.value(4).toInt() != 0;
        out.append(p);
    }
    if (stale) {
        // 文件被重新导出/改动：旧页码对不上，删除旧解析与旧行框（级联，下次入队重新解析）
        QSqlQuery del(db());
        del.prepare(QStringLiteral("DELETE FROM pdf_docs WHERE path = ?"));
        del.addBindValue(pdfPath);
        del.exec();
        del.prepare(QStringLiteral("DELETE FROM page_blocks WHERE path = ?"));
        del.addBindValue(pdfPath);
        del.exec();
        Logger::instance().info(
            QStringLiteral("PDF 解析已作废（文件已变更）：%1").arg(QFileInfo(pdfPath).fileName()));
        const_cast<PdfDocStore *>(this)->ftsReplacePath(pdfPath, {}); // 全文索引同步清空
        out.clear();
    }
    return out;
}

bool PdfDocStore::hasFreshParse(const QString &pdfPath) const
{
    return !pagesFor(pdfPath).isEmpty();
}

// ---- 全文检索（FTS5，W2 溯源底座；2026-11-16）----

void PdfDocStore::ensureFts() const
{
    if (!ensureDb() || m_ftsOk)
        return;
    QSqlQuery q(db());
    // fts5 可用性探测：建虚表失败（Qt SQLite 构建未启用 FTS5）→ 永久禁用并记日志
    if (q.exec(QStringLiteral(
            "CREATE VIRTUAL TABLE IF NOT EXISTS paper_fts USING fts5("
            "path UNINDEXED, page UNINDEXED, text)"))) {
        m_ftsOk = true;
        Logger::instance().info(QStringLiteral("文献全文检索：FTS5 就绪"));
    } else {
        m_ftsOk = false;
        Logger::instance().warn(QStringLiteral(
            "文献全文检索不可用（SQLite 无 FTS5）：%1").arg(q.lastError().text()));
    }
}

bool PdfDocStore::fullTextAvailable() const
{
    ensureFts();
    return m_ftsOk;
}

QVector<PdfDocStore::FtsHit> PdfDocStore::ftsSearch(const QString &query, int limit) const
{
    QVector<FtsHit> out;
    ensureFts();
    if (!m_ftsOk || query.trimmed().isEmpty())
        return out;
    QSqlQuery q(db());
    // fts5 MATCH（用户词原样；snippet 加高亮标记，读侧按 HTML 转义后使用）
    q.prepare(QStringLiteral(
        "SELECT path, page, snippet(paper_fts, 2, '[', ']', '…', 16) "
        "FROM paper_fts WHERE paper_fts MATCH ? ORDER BY rank LIMIT %1")
        .arg(qBound(1, limit, 50)));
    q.addBindValue(query.trimmed());
    if (!q.exec())
        return out;
    while (q.next()) {
        FtsHit h;
        h.path = q.value(0).toString();
        h.page = q.value(1).toInt();
        h.snippet = q.value(2).toString();
        out.append(h);
    }
    return out;
}

// FTS 索引同步维护由私有成员 ftsReplacePath 承担（replacePages/pagesFor 级联/removePdf 三处）

int PdfDocStore::pageCountFor(const QString &pdfPath) const
{
    if (pdfPath.isEmpty() || !ensureDb())
        return 0;
    const QFileInfo fi(pdfPath);
    if (!fi.exists())
        return 0;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT COUNT(*), pdf_size, pdf_mtime FROM pdf_docs WHERE path = ?"));
    q.addBindValue(pdfPath);
    if (!q.exec() || !q.next())
        return 0;
    // 指纹不符（文件被改）→ 旧数据不数：返回 0 但**不删**（只读约定）
    if (q.value(1).toLongLong() != fi.size()
        || q.value(2).toLongLong() != fi.lastModified().toMSecsSinceEpoch())
        return 0;
    return q.value(0).toInt();
}

bool PdfDocStore::replacePageBlocks(const QString &pdfPath, qint64 pdfSize, qint64 pdfMtimeMs,
                                    const QVector<PdfBox> &boxes)
{
    if (pdfPath.isEmpty() || !ensureDb())
        return false;
    // 整份替换（replacePages 已级联清过本表，此处仍先删一道：允许独立调用幂等）
    QSqlDatabase d = db();
    d.transaction();
    QSqlQuery q(d);
    q.prepare(QStringLiteral("DELETE FROM page_blocks WHERE path = ?"));
    q.addBindValue(pdfPath);
    if (!q.exec()) {
        d.rollback();
        Logger::instance().warn(QStringLiteral("PDF 库：行框清旧失败 — %1").arg(q.lastError().text()));
        return false;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.prepare(QStringLiteral(
        "INSERT INTO page_blocks(path, page, box_no, line_no, line_text, match_status, "
        "bbox_json, block_kind, pdf_size, pdf_mtime, updated_at) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));
    for (const PdfBox &b : boxes) {
        q.addBindValue(pdfPath);
        q.addBindValue(b.page);
        q.addBindValue(b.boxNo);
        q.addBindValue(b.lineNo);
        q.addBindValue(b.lineText.isNull() ? QString(QStringLiteral("")) : b.lineText);
        q.addBindValue(b.matchStatus.isNull() ? QString(QStringLiteral("unmatched")) : b.matchStatus);
        q.addBindValue(b.bboxJson.isNull() ? QString(QStringLiteral("[]")) : b.bboxJson);
        q.addBindValue(b.blockKind.isNull() ? QString(QStringLiteral("text")) : b.blockKind);
        q.addBindValue(pdfSize);
        q.addBindValue(pdfMtimeMs);
        q.addBindValue(now);
        if (!q.exec()) {
            d.rollback();
            Logger::instance().warn(QStringLiteral("PDF 库：行框写入失败（第 %1 页）— %2")
                                        .arg(b.page)
                                        .arg(q.lastError().text()));
            return false;
        }
    }
    d.commit();
    return true;
}

QVector<PdfBox> PdfDocStore::blocksFor(const QString &pdfPath) const
{
    QVector<PdfBox> out;
    if (pdfPath.isEmpty() || !ensureDb())
        return out;
    // 新鲜度语义同 pagesFor：与磁盘文件现指纹比对，不符就地作废删除（绝不引用旧几何）
    const QFileInfo fi(pdfPath);
    if (!fi.exists())
        return out;
    const qint64 size = fi.size();
    const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT page, box_no, line_no, line_text, match_status, bbox_json, block_kind, "
        "pdf_size, pdf_mtime FROM page_blocks WHERE path = ? ORDER BY page, box_no"));
    q.addBindValue(pdfPath);
    if (!q.exec())
        return out;
    bool stale = false;
    while (q.next()) {
        if (q.value(7).toLongLong() != size || q.value(8).toLongLong() != mtime) {
            stale = true;
            break;
        }
        PdfBox b;
        b.page = q.value(0).toInt();
        b.boxNo = q.value(1).toInt();
        b.lineNo = q.value(2).toInt();
        b.lineText = q.value(3).toString();
        b.matchStatus = q.value(4).toString();
        b.bboxJson = q.value(5).toString();
        b.blockKind = q.value(6).toString();
        out.append(b);
    }
    if (stale) {
        // 级联对称（2026-11-15 审计修：此前 blocksFor stale 只删行框不删页文本，
        // 与 pagesFor 的级联不对称——这里对齐为双删，自愈门组合更稳）
        QSqlQuery del(db());
        del.prepare(QStringLiteral("DELETE FROM pdf_docs WHERE path = ?"));
        del.addBindValue(pdfPath);
        del.exec();
        del.prepare(QStringLiteral("DELETE FROM page_blocks WHERE path = ?"));
        del.addBindValue(pdfPath);
        del.exec();
        Logger::instance().info(
            QStringLiteral("PDF 行框已作废（文件已变更）：%1").arg(QFileInfo(pdfPath).fileName()));
        out.clear();
    }
    return out;
}

bool PdfDocStore::hasBlocks(const QString &pdfPath) const
{
    if (pdfPath.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT pdf_size, pdf_mtime FROM page_blocks WHERE path = ? LIMIT 1"));
    q.addBindValue(pdfPath);
    if (!q.exec() || !q.next())
        return false;
    const QFileInfo fi(pdfPath);
    if (!fi.exists())
        return false;
    return q.value(0).toLongLong() == fi.size()
           && q.value(1).toLongLong() == fi.lastModified().toMSecsSinceEpoch();
}

bool PdfDocStore::link(const QString &videoPath, const QString &pdfPath)
{
    if (videoPath.isEmpty() || pdfPath.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT OR IGNORE INTO pdf_links(video_path, pdf_path, added_at) VALUES(?, ?, ?)"));
    q.addBindValue(videoPath);
    q.addBindValue(pdfPath);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("PDF 库：写入关联失败 — %1").arg(q.lastError().text()));
        return false;
    }
    emit changed(videoPath);
    return true;
}

bool PdfDocStore::unlink(const QString &videoPath, const QString &pdfPath)
{
    if (videoPath.isEmpty() || pdfPath.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM pdf_links WHERE video_path = ? AND pdf_path = ?"));
    q.addBindValue(videoPath);
    q.addBindValue(pdfPath);
    q.exec();
    q.prepare(QStringLiteral("DELETE FROM pdf_align WHERE video_path = ? AND pdf_path = ?"));
    q.addBindValue(videoPath);
    q.addBindValue(pdfPath);
    q.exec();
    emit changed(videoPath);
    return true;
}

QStringList PdfDocStore::pdfsForVideo(const QString &videoPath) const
{
    QStringList out;
    if (videoPath.isEmpty() || !ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT pdf_path FROM pdf_links WHERE video_path = ? ORDER BY added_at, pdf_path"));
    q.addBindValue(videoPath);
    if (!q.exec())
        return out;
    while (q.next())
        out << q.value(0).toString();
    return out;
}

QStringList PdfDocStore::allPapers() const
{
    QStringList out;
    if (!ensureDb())
        return out;
    QSqlQuery q(db());
    if (!q.exec(QStringLiteral("SELECT DISTINCT path FROM pdf_docs ORDER BY path")))
        return out;
    while (q.next())
        out << q.value(0).toString();
    return out;
}

QStringList PdfDocStore::videosForPdf(const QString &pdfPath) const
{
    QStringList out;
    if (pdfPath.isEmpty() || !ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT video_path FROM pdf_links WHERE pdf_path = ? ORDER BY added_at"));
    q.addBindValue(pdfPath);
    if (!q.exec())
        return out;
    while (q.next())
        out << q.value(0).toString();
    return out;
}

bool PdfDocStore::isLinked(const QString &videoPath, const QString &pdfPath) const
{
    if (videoPath.isEmpty() || pdfPath.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT 1 FROM pdf_links WHERE video_path = ? AND pdf_path = ? LIMIT 1"));
    q.addBindValue(videoPath);
    q.addBindValue(pdfPath);
    return q.exec() && q.next();
}

bool PdfDocStore::replaceAlign(const QString &videoPath, const QString &pdfPath,
                               const QVector<PdfAlignRange> &ranges)
{
    if (videoPath.isEmpty() || pdfPath.isEmpty() || !ensureDb())
        return false;
    QSqlDatabase d = db();
    d.transaction();
    QSqlQuery q(d);
    q.prepare(QStringLiteral("DELETE FROM pdf_align WHERE video_path = ? AND pdf_path = ?"));
    q.addBindValue(videoPath);
    q.addBindValue(pdfPath);
    if (!q.exec()) {
        d.rollback();
        return false;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.prepare(QStringLiteral(
        "INSERT INTO pdf_align(video_path, pdf_path, start_ms, end_ms, page, updated_at) "
        "VALUES(?, ?, ?, ?, ?, ?)"));
    for (const PdfAlignRange &r : ranges) {
        q.addBindValue(videoPath);
        q.addBindValue(pdfPath);
        q.addBindValue(r.startMs);
        q.addBindValue(r.endMs);
        q.addBindValue(r.page);
        q.addBindValue(now);
        if (!q.exec()) {
            d.rollback();
            Logger::instance().warn(QStringLiteral("PDF 库：对齐写入失败 — %1")
                                        .arg(q.lastError().text()));
            return false;
        }
    }
    d.commit();
    emit changed(videoPath);
    return true;
}

QVector<PdfAlignRange> PdfDocStore::alignFor(const QString &videoPath,
                                             const QString &pdfPath) const
{
    QVector<PdfAlignRange> out;
    if (videoPath.isEmpty() || pdfPath.isEmpty() || !ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT start_ms, end_ms, page FROM pdf_align "
        "WHERE video_path = ? AND pdf_path = ? ORDER BY start_ms"));
    q.addBindValue(videoPath);
    q.addBindValue(pdfPath);
    if (!q.exec())
        return out;
    while (q.next()) {
        PdfAlignRange r;
        r.startMs = q.value(0).toLongLong();
        r.endMs = q.value(1).toLongLong();
        r.page = q.value(2).toInt();
        out.append(r);
    }
    return out;
}

bool PdfDocStore::hasAlign(const QString &videoPath, const QString &pdfPath) const
{
    return !alignFor(videoPath, pdfPath).isEmpty();
}

void PdfDocStore::removeForVideo(const QString &videoPath)
{
    if (videoPath.isEmpty() || !ensureDb())
        return;
    // 双层架构语义（2026-11-13）：文献是全局资产——视频移除只清该视频的关联与对齐，
    // 解析页保留（文献层列表继续可见）；确要删除文献用文献层的 removePdf。
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM pdf_links WHERE video_path = ?"));
    q.addBindValue(videoPath);
    q.exec();
    q.prepare(QStringLiteral("DELETE FROM pdf_align WHERE video_path = ?"));
    q.addBindValue(videoPath);
    q.exec();
    emit changed(videoPath);
}

void PdfDocStore::removePdf(const QString &pdfPath)
{
    if (pdfPath.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM pdf_docs WHERE path = ?"));
    q.addBindValue(pdfPath);
    q.exec();
    q.prepare(QStringLiteral("DELETE FROM page_blocks WHERE path = ?"));
    q.addBindValue(pdfPath);
    q.exec();
    ftsReplacePath(pdfPath, {}); // 全文索引同步清空
    emit pdfChanged(pdfPath);
}
