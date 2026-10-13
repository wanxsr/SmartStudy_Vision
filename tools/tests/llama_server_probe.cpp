// ===== 常驻 llama-server 端到端探针 =====
// 真实启动 tools/llama 的 llama-server.exe + 1.5B 模型（懒启动→健康轮询→就绪），
// 再经 LlmUtils::postChat(endpoint=127.0.0.1) 发一次真实推理，校验新链路：
//   进程拉起 → /health 200 → OpenAI 兼容 chat/completions 出文本
// 模型/exe 缺失时 SKIP 正常退出。加载约 10~20s，探针总时限 90s+60s。
// 用法：见 tools/llama_server_probe.sh（编译运行一步完成）。
#include <QApplication>
#include <QEventLoop>
#include <QTimer>
#include <cstdio>

#include "llamaserver.h"
#include "llmutils.h"

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    QApplication app(argc, argv);

    auto &srv = LlamaServer::instance();
    if (!srv.available()) {
        std::printf("[SKIP] llama-server.exe 或 1.5B 模型缺失，探针跳过\n");
        return 0;
    }

    // —— 阶段1：等待服务就绪（GUI 线程用事件循环等信号；waitForReady 是给 worker 的）——
    int rc = 2;
    QEventLoop boot;
    QTimer bootLimit;
    bootLimit.setSingleShot(true);
    QObject::connect(&srv, &LlamaServer::ready, &boot, &QEventLoop::quit);
    QObject::connect(&srv, &LlamaServer::startFailed, &boot,
                     [&](const QString &reason) {
                         std::printf("[FAIL] startFailed: %s\n", reason.toUtf8().constData());
                         rc = 1;
                         boot.quit();
                     });
    QObject::connect(&bootLimit, &QTimer::timeout, &boot, [&] {
        std::printf("[FAIL] 90s 内未就绪\n");
        rc = 1;
        boot.quit();
    });
    srv.ensureStarted();
    bootLimit.start(90000);
    boot.exec();
    if (rc != 2) {
        srv.stop();
        return rc;
    }
    std::printf("server ready: port model=%s\n", srv.modelId().toUtf8().constData());

    // —— 阶段2：经 LlmUtils 走本地端点做一次真实推理 ——
    LlmUtils::ChatParams p;
    p.endpoint = srv.endpoint();
    p.model = srv.modelId();
    p.serviceLabel = QStringLiteral("本地 llama-server");
    p.temperature = 0.1;
    p.maxNewTokens = 32;
    p.stream = false;
    p.timeoutMs = 60000;
    QObject::connect(
        &srv, &LlamaServer::destroyed, &app, [] {});
    LlmUtils::postChat(
        QStringLiteral("用中文回答：一加一等于几？只回答数字。"), p,
        [&app, &rc](const QString &r) {
            std::printf("answer=%s\n", r.toUtf8().constData());
            // 1.5B 可能答阿拉伯"2"或中文"二"（提示词约束不完美），两者都算通
            rc = (r.contains(QLatin1String("2")) || r.contains(QLatin1String("二"))) ? 0 : 1;
            app.quit();
        },
        [&app, &rc](const QString &e) {
            std::printf("[FAIL] %s\n", e.toUtf8().constData());
            rc = 1;
            app.quit();
        });
    QTimer::singleShot(120000, &app, [&] {
        std::printf("[FAIL] 推理 120s 超时\n");
        rc = 1;
        app.quit();
    });
    app.exec();
    srv.stop();
    return rc;
}
