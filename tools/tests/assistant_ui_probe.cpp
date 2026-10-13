// ===== AI 助手对话窗离屏探针 =====
// QT_QPA_PLATFORM=offscreen 实例化 AssistantDialog，走一遍全部消息路径
// （用户气泡/流式增量/成功收尾/失败收尾/系统提示）与 linkifyTimestamps，
// 验证渲染不崩、时间戳换算正确。不测业务逻辑（意图引擎另有 agent_rules_selftest）。
// 用法：见 tools/tests/assistant_ui_probe.sh（编译运行一步完成）。
#include <QApplication>
#include <cstdio>

#include "assistantdialog.h"

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    AssistantDialog dlg(nullptr); // nullptr=纯对话模式（不带知识五视图右栏）
    dlg.setVideoInfo(QStringLiteral("当前视频：<test.mp4> · 时长 00:59"));
    dlg.appendUserMessage(QStringLiteral("帮我<生成>总结 & 跳到12:30"));
    dlg.beginAgentMessage();
    dlg.appendAgentDelta(QStringLiteral("部分"));
    dlg.appendAgentDelta(QStringLiteral("部分答案全文"));
    dlg.finishAgentMessage(true,
                           AssistantDialog::linkifyTimestamps(QStringLiteral("[12:30] 讲到二叉树\n[1:02:03] 收尾")));
    dlg.finishAgentMessage(false, QStringLiteral("出<错>了"));
    dlg.appendSystemMessage(QStringLiteral("✓ 任务完成"));

    // linkifyTimestamps：MM:SS 与 HH:MM:SS 换算、HTML 转义、无时间戳原样
    const QString two = AssistantDialog::linkifyTimestamps(QStringLiteral("[12:30]"));
    const QString three = AssistantDialog::linkifyTimestamps(QStringLiteral("[1:02:03]"));
    if (!two.contains(QStringLiteral("href=\"#t=750\""))) {
        std::printf("[FAIL] 12:30 应换算为 750 秒\n");
        return 1;
    }
    if (!three.contains(QStringLiteral("href=\"#t=3723\""))) {
        std::printf("[FAIL] 1:02:03 应换算为 3723 秒\n");
        return 1;
    }
    const QString esc = AssistantDialog::linkifyTimestamps(QStringLiteral("<a&b>"));
    if (esc.contains(QStringLiteral("<a&b>"))) {
        std::printf("[FAIL] HTML 未转义\n");
        return 1;
    }
    const QString plain = AssistantDialog::linkifyTimestamps(QStringLiteral("没有时间戳的一句"));
    if (plain.contains(QStringLiteral("href="))) {
        std::printf("[FAIL] 无时间戳不应产生链接\n");
        return 1;
    }
    std::printf("assistant ui probe OK\n");
    return 0;
}
