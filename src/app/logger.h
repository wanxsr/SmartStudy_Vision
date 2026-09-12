// ===== 全局日志系统：分级(debug/info/warn/error)输出到控制台并缓存于内存，供日志面板展示与导出。
#ifndef LOGGER_H
#define LOGGER_H

#include <QObject>
#include <QMutex>
#include <QString>
#include <QStringList>

namespace LogLevel {
enum Level {
    Debug = 0,
    Info,
    Warning,
    Error
};
}

// 全局日志单例。可在任意线程调用，内部加锁；通过信号把记录送到 UI 线程。
class Logger : public QObject
{
    Q_OBJECT
public:
    static Logger &instance();

    void log(int level, const QString &message);
    void info(const QString &message);
    void warn(const QString &message);
    void error(const QString &message);

    void clear();
    QString buffer() const;
    static QString levelName(int level);

signals:
    void messageLogged(int level, const QString &timestamp, const QString &message);

private:
    Logger() = default;
    ~Logger() override = default;
    Logger(const Logger &) = delete;
    Logger &operator=(const Logger &) = delete;

    mutable QMutex m_mutex;
    QStringList m_buffer;
    int m_maxEntries = 5000;
};

#endif // LOGGER_H
