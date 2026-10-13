// ===== 全局日志系统：分级(info/warn/error)转发到 Qt 日志（qDebug/qWarning/qCritical），
//        在 Qt Creator「应用程序输出」/控制台可见；initFileLogging() 后同时追加写入
//        AppDataLocation/logs/zhiying.log（发布版无控制台，文件是唯一的诊断出口）。
//        任意线程可调，内部加锁。
#ifndef LOGGER_H
#define LOGGER_H

#include <QObject>
#include <QMutex>
#include <QString>

namespace LogLevel {
enum Level {
    Debug = 0,
    Info,
    Warning,
    Error
};
}

// 全局日志单例。
class Logger : public QObject
{
    Q_OBJECT
public:
    static Logger &instance();

    // 安装 Qt 消息处理器，把全部 qDebug/qWarning/qCritical（含 Logger 转发的）落盘到
    // <AppData>/logs/zhiying.log，超 5MB 轮转为 .old；须在 QCoreApplication 组织/应用名
    // 设置之后调用。缺省 Qt 输出行为保留（Qt Creator/控制台仍可见）。
    static void initFileLogging();

    void log(int level, const QString &message);
    void info(const QString &message);
    void warn(const QString &message);
    void error(const QString &message);

private:
    Logger() = default;
    ~Logger() override = default;
    Logger(const Logger &) = delete;
    Logger &operator=(const Logger &) = delete;

    mutable QMutex m_mutex;
};

#endif // LOGGER_H
