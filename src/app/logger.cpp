#include "logger.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#include <cstdio>

namespace {

// 文件日志：超过该大小轮转为 .old（保留上一份，够定位大多数问题）
constexpr qint64 kMaxLogBytes = 5 * 1024 * 1024;

QMutex g_fileMutex;
QtMessageHandler g_prevHandler = nullptr;
bool g_handlerInstalled = false; // 幂等标志：qInstallMessageHandler 首装返回 nullptr，不能用 g_prevHandler 真值判断

QString logFilePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/logs/zhiying.log");
}

void appendToFile(const QString &line)
{
    QMutexLocker lock(&g_fileMutex);
    const QString path = logFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    // 超限轮转：删旧 .old，当前改名 .old，从头再写
    QFileInfo info(path);
    if (info.size() > kMaxLogBytes) {
        const QString old = path + QStringLiteral(".old");
        QFile::remove(old);
        QFile::rename(path, old);
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        return; // 目录不可写等场景静默放弃，只丢文件侧不影响运行
    f.write(line.toUtf8());
    f.write("\n");
}

void fileMessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    const char *typeStr = "Info";
    switch (type) {
    case QtDebugMsg: typeStr = "Debug"; break;
    case QtInfoMsg: typeStr = "Info"; break;
    case QtWarningMsg: typeStr = "Warning"; break;
    case QtCriticalMsg: typeStr = "Critical"; break;
    case QtFatalMsg: typeStr = "Fatal"; break;
    }
    QString line = QStringLiteral("[%1][%2] %3")
                       .arg(QDateTime::currentDateTime().toString(
                                QStringLiteral("yyyy-MM-dd HH:mm:ss")),
                            QString::fromLatin1(typeStr), msg);
    if (context.category && *context.category && qstrcmp(context.category, "default") != 0)
        line += QStringLiteral(" (%1)").arg(QString::fromLatin1(context.category));
    appendToFile(line);
    if (g_prevHandler) {
        g_prevHandler(type, context, msg);
    } else {
        // 无前手（首装的常态）：Qt 缺省输出已被本处理器替换，手动补一份到 stderr，
        // 保住"Qt Creator 应用程序输出/控制台仍可见"的承诺（GUI 无控制台时写入无害）
        const QByteArray raw = line.toUtf8();
        fprintf(stderr, "%s\n", raw.constData());
        fflush(stderr);
    }
}

} // namespace

Logger &Logger::instance()
{
    static Logger s_logger;
    return s_logger;
}

void Logger::initFileLogging()
{
    {
        QMutexLocker lock(&g_fileMutex);
        if (g_handlerInstalled) // 已安装过（幂等）
            return;
        g_prevHandler = qInstallMessageHandler(fileMessageHandler);
        g_handlerInstalled = true;
    }
    appendToFile(QStringLiteral("========== 知映启动 %1 ==========")
                     .arg(QDateTime::currentDateTime().toString(
                         QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
}

void Logger::log(int level, const QString &message)
{
    // 转发到 Qt 日志分类：Qt Creator「应用程序输出」/控制台可见，可经
    // QT_LOGGING_RULES 过滤。历史版本写入内存缓冲，但缓冲从未被任何界面读取。
    const QString line = QStringLiteral("[%1] %2")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")),
                                  message);
    switch (level) {
    case LogLevel::Warning:
        qWarning().noquote() << line;
        break;
    case LogLevel::Error:
        qCritical().noquote() << line;
        break;
    default:
        qDebug().noquote() << line;
        break;
    }
}

void Logger::info(const QString &message)
{
    log(LogLevel::Info, message);
}

void Logger::warn(const QString &message)
{
    log(LogLevel::Warning, message);
}

void Logger::error(const QString &message)
{
    log(LogLevel::Error, message);
}
