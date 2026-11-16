#include "apiconfigstore.h"

#include "logger.h"

#include <QDateTime>
#include <QDir>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>

namespace {

// 打开（懒建）子项目自己的配置库。返回默认连接；打开失败时记日志，
// 后续查询自然失败 → 调用方按"无配置"降级。
// 仅主线程使用（对话框 / 管线前置门 / compat getter 全在主线程），无需加锁。
QSqlDatabase db()
{
    static bool initialized = false;
    if (!initialized) {
        initialized = true;
        const QString dir =
            QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(dir);
        QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"));
        d.setDatabaseName(dir + QStringLiteral("/apiconfig.db"));
        if (!d.open()) {
            Logger::instance().error(QStringLiteral("API 配置库打开失败：%1")
                                         .arg(d.lastError().text()));
            return d;
        }
        QSqlQuery q(d);
        // 单行表（id 恒为 1）：配置就三个字段，键值表反而多余
        q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS api_config ("
            "id INTEGER PRIMARY KEY CHECK (id = 1),"
            "api_base TEXT NOT NULL DEFAULT '',"
            "api_key TEXT NOT NULL DEFAULT '',"
            "api_model TEXT NOT NULL DEFAULT '',"
            "updated_at TEXT)"));
    }
    return QSqlDatabase::database();
}

} // namespace

ApiConfigStore::Config ApiConfigStore::load()
{
    Config c;
    const QSqlDatabase d = db();
    if (!d.isOpen())
        return c;
    QSqlQuery q(d);
    q.exec(QStringLiteral(
        "SELECT api_base, api_key, api_model FROM api_config WHERE id = 1"));
    if (q.next()) {
        c.base = q.value(0).toString();
        c.key = q.value(1).toString();
        c.model = q.value(2).toString();
    }
    return c;
}

void ApiConfigStore::save(const QString &base, const QString &key, const QString &model)
{
    QSqlDatabase d = db();
    if (!d.isOpen()) {
        Logger::instance().warn(QStringLiteral("在线 API 配置未保存：配置库打开失败"));
        return;
    }
    QSqlQuery q(d);
    q.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO api_config (id, api_base, api_key, api_model, updated_at) "
        "VALUES (1, :base, :key, :model, :ts)"));
    q.bindValue(QStringLiteral(":base"), base);
    q.bindValue(QStringLiteral(":key"), key);
    q.bindValue(QStringLiteral(":model"), model);
    q.bindValue(QStringLiteral(":ts"),
                QDateTime::currentDateTime().toString(Qt::ISODate));
    if (!q.exec())
        Logger::instance().warn(QStringLiteral("在线 API 配置保存失败：%1")
                                    .arg(q.lastError().text()));
}

bool ApiConfigStore::isComplete()
{
    const Config c = load();
    return !c.base.isEmpty() && !c.key.isEmpty() && !c.model.isEmpty();
}
