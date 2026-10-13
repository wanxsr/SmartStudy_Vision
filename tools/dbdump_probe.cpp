// 一次性探针：导出 knowledge_point / knowledge_card 表内容，定位「术语网默认数据」来源
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QDebug>
#include <QCoreApplication>
#include <QVariant>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString dbPath = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                    : QStringLiteral("history.db");
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"));
    db.setDatabaseName(dbPath);
    if (!db.open()) {
        qWarning() << "open failed:" << db.lastError().text();
        return 1;
    }
    QSqlQuery q(db);
    auto dump = [&](const char *sql, const QStringList &cols) {
        qWarning() << "====" << sql;
        if (!q.exec(QString::fromUtf8(sql))) {
            qWarning() << "exec failed:" << q.lastError().text();
            return;
        }
        int n = 0;
        while (q.next()) {
            QStringList vals;
            for (const QString &c : cols)
                vals << q.value(c).toString();
            qWarning() << vals.join(QStringLiteral(" | "));
            ++n;
        }
        qWarning() << "-- rows:" << n;
    };
    dump("SELECT id, term, path, source, start_ms FROM knowledge_point "
         "ORDER BY path, start_ms",
         {"id", "term", "path", "source", "start_ms"});
    dump("SELECT id, type, sub_type, title, path FROM knowledge_card ORDER BY path, start_ms",
         {"id", "type", "sub_type", "title", "path"});
    dump("SELECT path, length(summary_text) FROM summary", {"path"});
    return 0;
}
