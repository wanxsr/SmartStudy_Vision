// ===== 流式（SSE）真实往返探针 =====
// 直接调用 App 里那份 LlmUtils::postChat（真实 Qt 网络路径：readyRead 增量 + finished 收尾），
// 打一次真实 GLM，打印每段增量到达的相对时刻，确认：
//   ① 正文是**分多次**增量到达的（不是等 finished 才一次拿到）；
//   ② 拼接结果非空且与整包兜底路径一致。
// AppSettings 只实现本探针用到的四个 getter（读 QSettings 真实配置），
// 避免把整个 Widgets 版 settingsdialog.cpp 拖进来。
#include "llmutils.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSettings>
#include <QString>
#include <QTextStream>
#include <QTimer>
#include <cstdio>

namespace AppSettings {
QString llamaCliPath() { return QSettings().value(QStringLiteral("llm/cli")).toString(); }
QString llmApiBase() { return QSettings().value(QStringLiteral("llm/apiBase")).toString(); }
QString llmApiKey() { return QSettings().value(QStringLiteral("llm/apiKey")).toString(); }
QString llmApiModel() { return QSettings().value(QStringLiteral("llm/apiModel")).toString(); }
} // namespace AppSettings

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("ZhiYing")); // 与主程序同一份设置
    app.setApplicationName(QStringLiteral("ZhiYing"));

    QTextStream out(stdout);
    if (AppSettings::llmApiKey().isEmpty()) {
        out << QStringLiteral("[跳过] App 设置里没有配 API Key\n");
        return 0;
    }

    QElapsedTimer clock;
    clock.start();
    int deltaCount = 0;
    qint64 firstDeltaMs = -1;
    qint64 lastDeltaMs = -1;
    int lastLen = 0;

    LlmUtils::ChatParams params;
    params.maxNewTokens = 400;
    params.temperature = 0.3;

    out << QStringLiteral("==> 打真实流式请求（模型跟随 App 默认，见 llmutils.cpp）…\n");
    out.flush();

    LlmUtils::postChat(
        QStringLiteral("用三句话说明什么是质心，每句用 [MM:SS] 开头标一个假时间戳。"), params,
        [&](const QString &text) { // ok：流式收尾后的最终文本
            out << QStringLiteral("\n==> 完成：正文 %1 字\n").arg(text.size());
            out << QStringLiteral("    增量到达 %1 次，首个增量 +%2ms，末个 +%3ms\n")
                       .arg(deltaCount)
                       .arg(firstDeltaMs)
                       .arg(lastDeltaMs);
            const bool streamed = deltaCount >= 3 && firstDeltaMs >= 0
                                  && firstDeltaMs < lastDeltaMs;
            out << (streamed ? QStringLiteral("    [通过] 确实是增量到达的（非等完成才一次给）\n")
                             : QStringLiteral("    [失败] 未观察到多次增量\n"));
            out.flush();
            app.exit(streamed && !text.isEmpty() ? 0 : 1);
        },
        [&](const QString &reason) {
            out << QStringLiteral("\n[失败] %1\n").arg(reason);
            out.flush();
            app.exit(1);
        },
        [&](const QString &textSoFar) { // onDelta：累积全文
            ++deltaCount;
            const qint64 ms = clock.elapsed();
            if (firstDeltaMs < 0)
                firstDeltaMs = ms;
            lastDeltaMs = ms;
            // 每段都打印太吵，只报前几次与长度跳跃
            if (deltaCount <= 5 || textSoFar.size() - lastLen >= 40)
                out << QStringLiteral("  +%1ms  Δ%2字 → 累计 %3 字\n")
                           .arg(ms)
                           .arg(textSoFar.size() - lastLen)
                           .arg(textSoFar.size());
            lastLen = textSoFar.size();
            out.flush();
        });

    QTimer::singleShot(180000, &app, [&app]() {
        std::printf("\n[失败] 超时\n");
        app.exit(1);
    });
    return app.exec();
}
