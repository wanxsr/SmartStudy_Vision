#include "protocollink.h"

#include "logger.h"

#include <QCoreApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>

namespace ProtocolLink {

namespace {

constexpr const char *kScheme = "zhiying";
// 管道名（QLocalServer 在 Windows 上是命名管道）。旧实例崩溃残留的管道由
// removeServer 清理后再监听。
constexpr const char *kPipeName = "ZhiYingJumpPipe";

QString scheme()
{
    return QString::fromLatin1(kScheme);
}

} // namespace

bool parseJumpUrl(const QString &url, QString *video, qint64 *tSec)
{
    const QUrl u = QUrl::fromUserInput(url.trimmed());
    if (!u.isValid() || u.scheme().compare(scheme(), Qt::CaseInsensitive) != 0)
        return false;
    // zhiying://open?video=...&t=12 —— "open" 是 host，参数在 query
    const QUrlQuery q(u);
    const QString v = q.queryItemValue(QStringLiteral("video"));
    if (v.trimmed().isEmpty())
        return false;
    if (video)
        *video = v.trimmed();
    if (tSec)
        *tSec = q.queryItemValue(QStringLiteral("t")).toLongLong();
    return true;
}

bool forwardToRunningInstance(const QString &url)
{
    QLocalSocket sock;
    sock.connectToServer(QString::fromLatin1(kPipeName));
    if (!sock.waitForConnected(500))
        return false; // 没有已运行的实例
    sock.write(url.toUtf8());
    if (!sock.waitForBytesWritten(1000)) {
        Logger::instance().warn(QStringLiteral("协议跳转转发失败：%1").arg(sock.errorString()));
        return false;
    }
    sock.disconnectFromServer();
    return true;
}

void startServer(const std::function<void(const QString &url)> &onJumpUrl)
{
    // 崩溃残留的命名管道会让 listen 失败，先清一次（幂等）
    QLocalServer::removeServer(QString::fromLatin1(kPipeName));
    auto *server = new QLocalServer(QCoreApplication::instance());
    if (!server->listen(QString::fromLatin1(kPipeName))) {
        Logger::instance().warn(
            QStringLiteral("协议跳转监听失败（不影响其他功能）：%1").arg(server->errorString()));
        server->deleteLater();
        return;
    }
    QObject::connect(server, &QLocalServer::newConnection,
                     [server, onJumpUrl]() {
                         while (QLocalSocket *conn = server->nextPendingConnection()) {
                             QObject::connect(conn, &QLocalSocket::readyRead, [conn, onJumpUrl]() {
                                 const QString url =
                                     QString::fromUtf8(conn->readAll().trimmed());
                                 if (!url.isEmpty())
                                     onJumpUrl(url);
                                 conn->disconnectFromServer();
                             });
                             // 兼容已写完就断开、来不及触发 readyRead 的情况
                             QObject::connect(conn, &QLocalSocket::disconnected, [conn]() {
                                 conn->deleteLater();
                             });
                         }
                     });
}

void registerProtocol()
{
    // HKCU\Software\Classes：无需管理员权限，只对当前用户生效（注销/重启不丢）。
    // 每次启动幂等写入——exe 挪位置后，下次启动自动把命令指回新位置。
#ifdef Q_OS_WIN
    QSettings rs(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"),
                 QSettings::NativeFormat);
    const QString root = QStringLiteral("%1").arg(scheme());
    const QString exe = QCoreApplication::applicationFilePath();
    const QString command = QStringLiteral("\"%1\" \"%2\"").arg(exe, QStringLiteral("%1"));
    const QString existing = rs.value(root + QStringLiteral("/shell/open/command/.")).toString();
    if (existing == command
        && rs.contains(root + QStringLiteral("/URL Protocol")))
        return; // 已注册且指向当前 exe：不重复写注册表
    rs.setValue(root + QStringLiteral("/."), QStringLiteral("URL:知映跳转协议"));
    rs.setValue(root + QStringLiteral("/URL Protocol"), QString());
    rs.setValue(root + QStringLiteral("/shell/open/command/."),
                command);
    rs.sync();
    if (rs.status() == QSettings::AccessError) {
        Logger::instance().warn(QStringLiteral("zhiying:// 协议注册失败（注册表写入受限？）"));
        return;
    }
    Logger::instance().info(QStringLiteral("zhiying:// 协议已注册（当前用户）"));
#else
    Q_UNUSED(scheme);
#endif
}

} // namespace ProtocolLink
