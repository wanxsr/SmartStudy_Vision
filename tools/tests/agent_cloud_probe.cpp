// ===== AI 助手云端意图探针 =====
// 用真实在线 Key 打一次 glm-4-flash-250414，校验"提示词 → 严格 JSON → 指令"契约在真模型下
// 成立（离线规则另有 agent_rules_selftest，不依赖网络）。读取用户已配置的 llm/apiKey。
// 用法：见 tools/tests/assistant_cloud_probe.sh（编译运行一步完成）。
#include <QApplication>
#include <QTimer>
#include <QSet>
#include <cstdio>

#include "knowledgeagent.h"
#include "logger.h"

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    QApplication app(argc, argv);

    // 模拟"讲座视频、字幕已完整、有总结无导图"的现场
    AgentContext ctx;
    ctx.videoName = QStringLiteral("lecture03.mp4");
    ctx.durationMs = 2712000;
    ctx.positionMs = 750000;
    ctx.cueCount = 328;
    ctx.subtitlesComplete = true;
    ctx.hasSummary = true;
    ctx.cardCount = 12;
    ctx.pointCount = 8;
    ctx.clipCount = 5;
    ctx.hasMindMap = false;

    KnowledgeAgent agent;
    if (!agent.available()) {
        std::printf("[SKIP] 未配置在线 Key（llm/apiKey 为空），云端探针跳过\n");
        return 0;
    }

    int rc = 2;
    // 注意：探针句必须本地规则听不懂（否则快路径 0ms 直接返回，测不到云端契约）。
    // 此句无 总结/卡片/导图/文档/知识点/搜索/跳转 等关键词 → 必然走云端 JSON 解析。
    const QString utterance = QStringLiteral("帮我把这门课值得留下来的东西都准备好");
    const auto onResolved = [&app, &rc](const AgentCommand &c) {
        std::printf("action=%s\n", c.action.toUtf8().constData());
        std::printf("reply=%s\n", c.reply.toUtf8().constData());
        // 含糊的"准备好知识材料"应被云端归类为知识生成/文档编排类动作
        static const QSet<QString> ok = { QStringLiteral("generate_doc"),
                                          QStringLiteral("summary"),
                                          QStringLiteral("knowledge_points"),
                                          QStringLiteral("cards"),
                                          QStringLiteral("mindmap") };
        rc = ok.contains(c.action) ? 0 : 1;
        app.quit();
    };
    QObject::connect(&agent, &KnowledgeAgent::resolved, onResolved);
    QObject::connect(&agent, &KnowledgeAgent::failed,
                     [&app, &rc](const QString &reason) {
                         std::printf("[FAIL] %s\n", reason.toUtf8().constData());
                         rc = 1;
                         app.quit();
                     });

    agent.resolveAsync(ctx, utterance);
    QTimer::singleShot(45000, [&app]() {
        std::printf("[FAIL] 45s 超时无响应\n");
        app.quit();
    });
    app.exec();
    return rc;
}
