#include "cardstore.h"

#include "historystore.h"
#include "logger.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>
#include <algorithm>

namespace {

constexpr int kTitleCap = 60;    // 标题入库上限
constexpr int kSummaryCap = 4000;// 摘要/答案上限（答疑答案可较长）
constexpr int kDetailCap = 6000; // 详细讲解上限（分段卡的详解正文）
constexpr int kKeywordCap = 8;   // 每卡关键词条数上限
constexpr int kKeywordLen = 30;  // 单个关键词长度上限
constexpr int kOcrCap = 4000;    // 单帧 OCR 文字上限

QSqlDatabase db()
{
    return QSqlDatabase::database(QStringLiteral("history"));
}

QStringList keywordsFromJson(const QString &json)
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

QString keywordsToJson(const QStringList &kws)
{
    QStringList clean;
    for (const QString &k : kws) {
        const QString s = k.trimmed().left(kKeywordLen);
        if (!s.isEmpty() && !clean.contains(s))
            clean << s;
        if (clean.size() >= kKeywordCap)
            break;
    }
    return QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(clean)).toJson(QJsonDocument::Compact));
}

// null QString 绑定 QSqlQuery 会变 SQL NULL，撞 NOT NULL 约束——统一收敛成空串
QString nz(const QString &s)
{
    const QString t = s.trimmed();
    return t.isNull() ? QString(QStringLiteral("")) : t;
}

// 模型输出的边界收紧：截断、去空
KnowledgeCard normalized(const KnowledgeCard &in, const QString &path)
{
    KnowledgeCard c = in;
    c.path = nz(path);
    c.title = nz(in.title).left(kTitleCap);
    c.summary = nz(in.summary).left(kSummaryCap);
    c.detail = nz(in.detail).left(kDetailCap);
    c.subType = nz(in.subType).left(kKeywordLen).toLower();
    c.thumbPath = nz(in.thumbPath);
    c.ocrText = nz(in.ocrText);
    return c;
}

KnowledgeCard readCard(QSqlQuery &q)
{
    KnowledgeCard c;
    c.id = q.value(0).toInt();
    c.path = q.value(1).toString();
    c.type = q.value(2).toInt();
    c.subType = q.value(3).toString();
    c.title = q.value(4).toString();
    c.summary = q.value(5).toString();
    c.detail = q.value(6).toString();
    c.keywords = keywordsFromJson(q.value(7).toString());
    c.startMs = q.value(8).toLongLong();
    c.endMs = q.value(9).toLongLong();
    c.thumbPath = q.value(10).toString();
    c.ocrText = q.value(11).toString();
    c.createdAt = q.value(12).toLongLong();
    c.updatedAt = q.value(13).toLongLong();
    return c;
}

const char *kCardColumns =
    "id,path,type,sub_type,title,summary,detail,keywords,start_ms,end_ms,thumb_path,ocr_text,"
    "created_at,updated_at";

} // namespace

QString KnowledgeCard::typeName() const
{
    switch (type) {
    case Segment:
        return QStringLiteral("分段");
    case Qa:
        return QStringLiteral("答疑");
    case Breakpoint:
        return QStringLiteral("断点");
    case Overview:
        return QStringLiteral("总览");
    }
    return QString();
}

QString KnowledgeCard::subTypeName(const QString &subType)
{
    if (subType == QLatin1String("keypoint"))
        return QStringLiteral("重点");
    if (subType == QLatin1String("concept"))
        return QStringLiteral("概念");
    if (subType == QLatin1String("formula"))
        return QStringLiteral("公式");
    if (subType == QLatin1String("example"))
        return QStringLiteral("例题");
    if (subType == QLatin1String("question"))
        return QStringLiteral("提问");
    return QStringLiteral("总结");
}

CardStore &CardStore::instance()
{
    static CardStore s;
    return s;
}

CardStore::CardStore(QObject *parent)
    : QObject(parent)
{
    ensureDb();
}

bool CardStore::ensureDb() const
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
        Logger::instance().error(QStringLiteral("知识卡片库：数据库连接不可用"));
        return false;
    }

    QSqlQuery q(d);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS knowledge_card("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "path TEXT NOT NULL,"
            "type INTEGER NOT NULL DEFAULT 0,"
            "sub_type TEXT NOT NULL DEFAULT '',"
            "title TEXT NOT NULL DEFAULT '',"
            "summary TEXT NOT NULL DEFAULT '',"
            "keywords TEXT NOT NULL DEFAULT '[]',"
            "start_ms INTEGER NOT NULL DEFAULT 0,"
            "end_ms INTEGER NOT NULL DEFAULT 0,"
            "thumb_path TEXT NOT NULL DEFAULT '',"
            "ocr_text TEXT NOT NULL DEFAULT '',"
            "created_at INTEGER NOT NULL DEFAULT 0,"
            "updated_at INTEGER NOT NULL DEFAULT 0)"))) {
        Logger::instance().error(
            QStringLiteral("知识卡片库：建表失败：%1").arg(q.lastError().text()));
        return false;
    }
    // 旧库迁移：detail 列（卡片「详细讲解」正文，2026-09 深化改造新增）。
    // 已有列时 ALTER 报错忽略（与 HistoryStore 迁移同惯例）
    q.exec(QStringLiteral(
        "ALTER TABLE knowledge_card ADD COLUMN detail TEXT NOT NULL DEFAULT ''"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_kc_path ON knowledge_card(path)"));
    // 导出清单：卡片 → Vault 文件的映射与内容指纹（增量同步）
    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS export_manifest("
        "card_id INTEGER PRIMARY KEY,"
        "rel_path TEXT NOT NULL,"
        "content_hash TEXT NOT NULL,"
        "updated_at INTEGER NOT NULL DEFAULT 0)"));
    // 断点帧 OCR 缓存：视频内容(size/mtime)变了旧识别自动作废（查询时比对）
    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS frame_ocr("
        "path TEXT NOT NULL,"
        "time_ms INTEGER NOT NULL,"
        "video_size INTEGER NOT NULL DEFAULT 0,"
        "video_mtime INTEGER NOT NULL DEFAULT 0,"
        "ocr_text TEXT NOT NULL DEFAULT '',"
        "updated_at INTEGER NOT NULL DEFAULT 0,"
        "PRIMARY KEY(path, time_ms))"));
    m_dbOk = true;
    return true;
}

int CardStore::replaceSegmentCards(const QString &path, QVector<KnowledgeCard> cards)
{
    if (path.isEmpty() || !ensureDb())
        return -1;

    QVector<KnowledgeCard> clean;
    for (const KnowledgeCard &raw : cards) {
        KnowledgeCard c = normalized(raw, path);
        if (c.title.isEmpty() && c.summary.isEmpty())
            continue; // 标题摘要全空的废卡不入库
        clean << c;
    }
    std::sort(clean.begin(), clean.end(),
              [](const KnowledgeCard &a, const KnowledgeCard &b) { return a.startMs < b.startMs; });

    QSqlDatabase d = db();
    if (!d.transaction()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：开启事务失败：%1").arg(d.lastError().text()));
        return -1;
    }

    // 旧分段卡连同其导出清单一并删（导出的文件由 ObsidianExport::purgeFiles/增量同步处理）
    QSqlQuery del(d);
    del.prepare(QStringLiteral(
        "DELETE FROM export_manifest WHERE card_id IN "
        "(SELECT id FROM knowledge_card WHERE path = ? AND type = %1)")
                    .arg(QString::number(int(KnowledgeCard::Segment))));
    del.addBindValue(path);
    if (!del.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：清理旧导出清单失败：%1").arg(del.lastError().text()));
        d.rollback();
        return -1;
    }
    del.prepare(QStringLiteral("DELETE FROM knowledge_card WHERE path = ? AND type = %1")
                    .arg(QString::number(int(KnowledgeCard::Segment))));
    del.addBindValue(path);
    if (!del.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：清理旧卡片失败：%1").arg(del.lastError().text()));
        d.rollback();
        return -1;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    int written = 0;
    for (const KnowledgeCard &c : clean) {
        QSqlQuery ins(d);
        ins.prepare(QStringLiteral(
            "INSERT INTO knowledge_card(path,type,sub_type,title,summary,detail,keywords,"
            "start_ms,end_ms,thumb_path,ocr_text,created_at,updated_at) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)"));
        ins.addBindValue(c.path);
        ins.addBindValue(c.type);
        ins.addBindValue(c.subType);
        ins.addBindValue(c.title);
        ins.addBindValue(c.summary);
        ins.addBindValue(c.detail);
        ins.addBindValue(keywordsToJson(c.keywords));
        ins.addBindValue(c.startMs);
        ins.addBindValue(c.endMs);
        ins.addBindValue(c.thumbPath);
        ins.addBindValue(c.ocrText.left(kOcrCap));
        ins.addBindValue(now);
        ins.addBindValue(now);
        if (ins.exec())
            ++written;
        else
            Logger::instance().warn(QStringLiteral("知识卡片库：写入「%1」失败：%2")
                                        .arg(c.title, ins.lastError().text()));
    }

    if (!d.commit()) {
        Logger::instance().warn(QStringLiteral("知识卡片库：提交失败：%1").arg(d.lastError().text()));
        d.rollback();
        return -1;
    }
    emit changed(path);
    return written;
}

int CardStore::addCard(KnowledgeCard *card)
{
    if (!card || card->path.isEmpty() || !ensureDb())
        return -1;
    KnowledgeCard c = normalized(*card, card->path);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT INTO knowledge_card(path,type,sub_type,title,summary,detail,keywords,"
        "start_ms,end_ms,thumb_path,ocr_text,created_at,updated_at) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)"));
    q.addBindValue(c.path);
    q.addBindValue(c.type);
    q.addBindValue(c.subType);
    q.addBindValue(c.title);
    q.addBindValue(c.summary);
    q.addBindValue(c.detail);
    q.addBindValue(keywordsToJson(c.keywords));
    q.addBindValue(c.startMs);
    q.addBindValue(c.endMs);
    q.addBindValue(c.thumbPath);
    q.addBindValue(c.ocrText.left(kOcrCap));
    q.addBindValue(now);
    q.addBindValue(now);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：写入「%1」失败：%2").arg(c.title, q.lastError().text()));
        return -1;
    }
    card->id = q.lastInsertId().toInt();
    emit changed(c.path);
    return card->id;
}

bool CardStore::removeCard(int cardId)
{
    if (cardId <= 0 || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT path FROM knowledge_card WHERE id = ?"));
    q.addBindValue(cardId);
    QString path;
    if (q.exec() && q.next())
        path = q.value(0).toString();
    q.prepare(QStringLiteral("DELETE FROM export_manifest WHERE card_id = ?"));
    q.addBindValue(cardId);
    q.exec();
    q.prepare(QStringLiteral("DELETE FROM knowledge_card WHERE id = ?"));
    q.addBindValue(cardId);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：删除卡片失败：%1").arg(q.lastError().text()));
        return false;
    }
    if (!path.isEmpty())
        emit changed(path);
    return true;
}

// 手动编辑保存：只改用户可编辑字段，路径/缩略图/OCR/创建时间不动
bool CardStore::updateCard(const KnowledgeCard &card)
{
    if (card.id <= 0 || !ensureDb())
        return false;
    const KnowledgeCard c = normalized(card, card.path);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "UPDATE knowledge_card SET type=?, sub_type=?, title=?, summary=?, detail=?, "
        "keywords=?, start_ms=?, end_ms=?, updated_at=? WHERE id=?"));
    q.addBindValue(c.type);
    q.addBindValue(c.subType);
    q.addBindValue(c.title);
    q.addBindValue(c.summary);
    q.addBindValue(c.detail);
    q.addBindValue(keywordsToJson(c.keywords));
    q.addBindValue(c.startMs);
    q.addBindValue(c.endMs);
    q.addBindValue(now);
    q.addBindValue(c.id);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：更新「%1」失败：%2").arg(c.title, q.lastError().text()));
        return false;
    }
    emit changed(c.path);
    return true;
}

QVector<KnowledgeCard> CardStore::cardsFor(const QString &path) const
{
    QVector<KnowledgeCard> out;
    if (path.isEmpty() || !ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT %1 FROM knowledge_card WHERE path = ? "
                             "ORDER BY start_ms, id").arg(QLatin1String(kCardColumns)));
    q.addBindValue(path);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：读取失败：%1").arg(q.lastError().text()));
        return out;
    }
    while (q.next())
        out << readCard(q);
    return out;
}

KnowledgeCard CardStore::cardById(int cardId) const
{
    KnowledgeCard c;
    if (cardId <= 0 || !ensureDb())
        return c;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT %1 FROM knowledge_card WHERE id = ?")
                  .arg(QLatin1String(kCardColumns)));
    q.addBindValue(cardId);
    if (q.exec() && q.next())
        c = readCard(q);
    return c;
}

int CardStore::countFor(const QString &path) const
{
    if (path.isEmpty() || !ensureDb())
        return 0;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT COUNT(*) FROM knowledge_card WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || !q.next())
        return 0;
    return q.value(0).toInt();
}

void CardStore::removeFor(const QString &path)
{
    if (path.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    // 导出清单一并删（引用该视频卡片的行）
    q.prepare(QStringLiteral("DELETE FROM export_manifest WHERE card_id IN "
                             "(SELECT id FROM knowledge_card WHERE path = ?)"));
    q.addBindValue(path);
    q.exec();
    q.prepare(QStringLiteral("DELETE FROM knowledge_card WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：删除失败：%1").arg(q.lastError().text()));
        return;
    }
    removeOcrFor(path);
    emit changed(path);
}

QVector<CardManifestEntry> CardStore::manifestFor(const QString &path) const
{
    QVector<CardManifestEntry> out;
    if (path.isEmpty() || !ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT m.card_id, m.rel_path, m.content_hash FROM export_manifest m "
        "JOIN knowledge_card c ON c.id = m.card_id WHERE c.path = ? ORDER BY m.card_id"));
    q.addBindValue(path);
    if (!q.exec())
        return out;
    while (q.next()) {
        CardManifestEntry e;
        e.cardId = q.value(0).toInt();
        e.relPath = q.value(1).toString();
        e.contentHash = q.value(2).toString();
        out << e;
    }
    return out;
}

bool CardStore::setManifest(int cardId, const QString &relPath, const QString &contentHash)
{
    if (cardId <= 0 || relPath.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT INTO export_manifest(card_id,rel_path,content_hash,updated_at) VALUES(?,?,?,?) "
        "ON CONFLICT(card_id) DO UPDATE SET rel_path = ?, content_hash = ?, "
        "updated_at = ?"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(cardId);
    q.addBindValue(relPath);
    q.addBindValue(contentHash);
    q.addBindValue(now);
    q.addBindValue(relPath);
    q.addBindValue(contentHash);
    q.addBindValue(now);
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：导出清单写入失败：%1").arg(q.lastError().text()));
        return false;
    }
    return true;
}

void CardStore::removeManifest(int cardId)
{
    if (cardId <= 0 || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM export_manifest WHERE card_id = ?"));
    q.addBindValue(cardId);
    q.exec();
}

void CardStore::removeManifestFor(const QString &path)
{
    if (path.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM export_manifest WHERE card_id IN "
                             "(SELECT id FROM knowledge_card WHERE path = ?)"));
    q.addBindValue(path);
    q.exec();
}

int CardStore::removeOrphanManifests()
{
    if (!ensureDb())
        return 0;
    QSqlQuery q(db());
    // 分段卡整批替换会把旧卡的清单行留在库里（card_id 已无对应卡片），
    // 这些行既无法反查视频也无法被增量同步使用，全库一并清掉
    q.prepare(QStringLiteral("DELETE FROM export_manifest WHERE card_id NOT IN "
                             "(SELECT id FROM knowledge_card)"));
    if (!q.exec()) {
        Logger::instance().warn(
            QStringLiteral("知识卡片库：孤儿清单清理失败：%1").arg(q.lastError().text()));
        return 0;
    }
    return q.numRowsAffected();
}

bool CardStore::ocrFor(const QString &path, qint64 timeMs, qint64 videoSize,
                       qint64 videoMtimeMs, QString *out) const
{
    if (path.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT video_size, video_mtime, ocr_text FROM frame_ocr WHERE path = ? AND time_ms = ?"));
    q.addBindValue(path);
    q.addBindValue(timeMs);
    if (!q.exec() || !q.next())
        return false;
    // 视频被改动/重新导出 → 旧帧内容对不上，视为无缓存
    if (q.value(0).toLongLong() != videoSize || q.value(1).toLongLong() != videoMtimeMs)
        return false;
    if (out)
        *out = q.value(2).toString();
    return true;
}

void CardStore::setOcr(const QString &path, qint64 timeMs, qint64 videoSize,
                       qint64 videoMtimeMs, const QString &text)
{
    if (path.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT INTO frame_ocr(path,time_ms,video_size,video_mtime,ocr_text,updated_at) "
        "VALUES(?,?,?,?,?,?) ON CONFLICT(path, time_ms) DO UPDATE SET "
        "video_size = ?, video_mtime = ?, ocr_text = ?, updated_at = ?"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString clean = text.trimmed().left(kOcrCap);
    q.addBindValue(path);
    q.addBindValue(timeMs);
    q.addBindValue(videoSize);
    q.addBindValue(videoMtimeMs);
    q.addBindValue(clean);
    q.addBindValue(now);
    q.addBindValue(videoSize);
    q.addBindValue(videoMtimeMs);
    q.addBindValue(clean);
    q.addBindValue(now);
    if (!q.exec())
        Logger::instance().warn(
            QStringLiteral("知识卡片库：OCR 缓存写入失败：%1").arg(q.lastError().text()));
}

QVector<QPair<qint64, QString>> CardStore::ocrListFor(const QString &path, qint64 videoSize,
                                                      qint64 videoMtimeMs) const
{
    QVector<QPair<qint64, QString>> out;
    if (path.isEmpty() || !ensureDb())
        return out;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "SELECT time_ms, video_size, video_mtime, ocr_text FROM frame_ocr "
        "WHERE path = ? ORDER BY time_ms"));
    q.addBindValue(path);
    if (!q.exec())
        return out;
    while (q.next()) {
        // 指纹不符的行=视频改动前的旧缓存（ocrFor 同口径）：跳过不返回，留给
        // 下一轮卡片管线按新指纹重录
        if (q.value(1).toLongLong() != videoSize || q.value(2).toLongLong() != videoMtimeMs)
            continue;
        out.append({ q.value(0).toLongLong(), q.value(3).toString() });
    }
    return out;
}

void CardStore::removeOcrFor(const QString &path)
{
    if (path.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM frame_ocr WHERE path = ?"));
    q.addBindValue(path);
    q.exec();
}
