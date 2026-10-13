#include "docassetstore.h"

#include "historystore.h"
#include "logger.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

namespace {

QSqlDatabase db()
{
    return QSqlDatabase::database(QStringLiteral("history"));
}

QString keyframesToJson(const QVector<KeyframeItem> &items)
{
    QJsonArray arr;
    for (const KeyframeItem &k : items) {
        QJsonObject o;
        o.insert(QStringLiteral("ms"), double(k.ms));
        o.insert(QStringLiteral("caption"), k.caption);
        o.insert(QStringLiteral("thumb"), k.thumb);
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QVector<KeyframeItem> keyframesFromJson(const QString &json)
{
    QVector<KeyframeItem> out;
    const QJsonArray arr = QJsonDocument::fromJson(json.toUtf8()).array();
    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        KeyframeItem k;
        k.ms = qint64(o.value(QStringLiteral("ms")).toDouble());
        k.caption = o.value(QStringLiteral("caption")).toString();
        k.thumb = o.value(QStringLiteral("thumb")).toString();
        out << k;
    }
    return out;
}

QString quizToJson(const QVector<QuizItem> &items)
{
    QJsonArray arr;
    for (const QuizItem &q : items) {
        QJsonObject o;
        o.insert(QStringLiteral("q"), q.question);
        o.insert(QStringLiteral("a"), q.answer);
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QVector<QuizItem> quizFromJson(const QString &json)
{
    QVector<QuizItem> out;
    const QJsonArray arr = QJsonDocument::fromJson(json.toUtf8()).array();
    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        QuizItem q;
        q.question = o.value(QStringLiteral("q")).toString();
        q.answer = o.value(QStringLiteral("a")).toString();
        out << q;
    }
    return out;
}

} // namespace

DocAssetStore::DocAssetStore(QObject *parent)
    : QObject(parent)
{
    ensureDb();
}

DocAssetStore &DocAssetStore::instance()
{
    static DocAssetStore s;
    return s;
}

bool DocAssetStore::ensureDb() const
{
    if (m_dbOk && db().isOpen())
        return true;
    HistoryStore::instance(); // 确保连接初始化
    if (!db().isOpen()) {
        Logger::instance().warn(QStringLiteral("DocAssetStore：history 数据库不可用"));
        return false;
    }
    QSqlQuery q(db());
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS doc_assets("
            "path TEXT NOT NULL,"
            "kind TEXT NOT NULL,"
            "data_json TEXT NOT NULL,"
            "updated_at INTEGER NOT NULL DEFAULT 0,"
            "PRIMARY KEY(path, kind))"))) {
        Logger::instance().warn(QStringLiteral("DocAssetStore：建表失败 — %1")
                                    .arg(q.lastError().text()));
        return false;
    }
    m_dbOk = true;
    return true;
}

bool DocAssetStore::writeKind(const QString &path, const QString &kind, const QString &json)
{
    if (path.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO doc_assets(path, kind, data_json, updated_at) "
        "VALUES(?, ?, ?, ?)"));
    q.addBindValue(path);
    q.addBindValue(kind);
    q.addBindValue(json);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!q.exec()) {
        Logger::instance().warn(QStringLiteral("DocAssetStore：写入失败(%1) — %2")
                                    .arg(kind, q.lastError().text()));
        return false;
    }
    emit changed(path);
    return true;
}

bool DocAssetStore::readKind(const QString &path, const QString &kind, QString *json) const
{
    if (path.isEmpty() || !ensureDb())
        return false;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT data_json FROM doc_assets WHERE path = ? AND kind = ?"));
    q.addBindValue(path);
    q.addBindValue(kind);
    if (!q.exec() || !q.next())
        return false;
    if (json)
        *json = q.value(0).toString();
    return true;
}

bool DocAssetStore::setKeyframes(const QString &path, const QVector<KeyframeItem> &items)
{
    return writeKind(path, QStringLiteral("keyframes"), keyframesToJson(items));
}

bool DocAssetStore::setQuiz(const QString &path, const QVector<QuizItem> &items)
{
    return writeKind(path, QStringLiteral("quiz"), quizToJson(items));
}

bool DocAssetStore::getKeyframes(const QString &path, QVector<KeyframeItem> *out) const
{
    QString json;
    if (!readKind(path, QStringLiteral("keyframes"), &json))
        return false;
    if (out)
        *out = keyframesFromJson(json);
    return true;
}

bool DocAssetStore::getQuiz(const QString &path, QVector<QuizItem> *out) const
{
    QString json;
    if (!readKind(path, QStringLiteral("quiz"), &json))
        return false;
    if (out)
        *out = quizFromJson(json);
    return true;
}

bool DocAssetStore::hasKeyframes(const QString &path) const
{
    return readKind(path, QStringLiteral("keyframes"), nullptr);
}

bool DocAssetStore::hasQuiz(const QString &path) const
{
    return readKind(path, QStringLiteral("quiz"), nullptr);
}

void DocAssetStore::removeFor(const QString &path)
{
    if (path.isEmpty() || !ensureDb())
        return;
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM doc_assets WHERE path = ?"));
    q.addBindValue(path);
    if (!q.exec() || q.numRowsAffected() <= 0)
        return;
    emit changed(path);
}
