// Logger 桩实现（不链接真实 logger，避免拖入 moc 依赖）：SubtitleCache 自测与
// agent_cloud_probe 等探针在编译时把本目录放在 -I 最前面，源码里的
// #include "logger.h" 会先命中这里（真实 Logger 是 QObject 版，见 src/app/logger.h）。
#ifndef LOGGER_H
#define LOGGER_H

#include <QString>

namespace LogLevel {
enum Level { Debug = 0, Info, Warning, Error };
}

class Logger
{
public:
    static Logger &instance()
    {
        static Logger l;
        return l;
    }
    void info(const QString &) const {}
    void warn(const QString &) const {}
    void error(const QString &) const {}
};

#endif // LOGGER_H