#include "logger.h"

#include <QDateTime>

Logger &Logger::instance()
{
    static Logger s_logger;
    return s_logger;
}

QString Logger::levelName(int level)
{
    switch (level) {
    case LogLevel::Debug:
        return QStringLiteral("调试");
    case LogLevel::Info:
        return QStringLiteral("信息");
    case LogLevel::Warning:
        return QStringLiteral("警告");
    case LogLevel::Error:
        return QStringLiteral("错误");
    }
    return QStringLiteral("未知");
}

void Logger::log(int level, const QString &message)
{
    const QString timestamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    {
        QMutexLocker locker(&m_mutex);
        m_buffer.append(QStringLiteral("[%1] [%2] %3")
                            .arg(timestamp, levelName(level), message));
        while (m_buffer.size() > m_maxEntries)
            m_buffer.removeFirst();
    }
    emit messageLogged(level, timestamp, message);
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

void Logger::clear()
{
    QMutexLocker locker(&m_mutex);
    m_buffer.clear();
}

QString Logger::buffer() const
{
    QMutexLocker locker(&m_mutex);
    return m_buffer.join(QLatin1Char('\n'));
}
