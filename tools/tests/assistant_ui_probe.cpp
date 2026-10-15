// ===== AI 助手对话窗离屏探针 =====
// QT_QPA_PLATFORM=offscreen 实例化 AssistantDialog，走一遍全部消息路径
// （用户气泡/流式增量/成功收尾/失败收尾/系统提示）与 linkifyTimestamps，
// 验证渲染不崩、时间戳换算正确。不测业务逻辑（意图引擎另有 agent_rules_selftest）。
// 用法：见 tools/tests/assistant_ui_probe.sh（编译运行一步完成）。
#include <QApplication>
#include <QLineEdit>
#include <QPushButton>
#include <QThread>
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

    // 双击暂停保护（10-13 第五轮修复）：生成中点暂停 → 400ms 内第二击落在已变回
    // 「发送」的按钮上不得把草稿误发；超过保护窗后恢复正常发送。
    {
        int sends = 0, stops = 0;
        QObject::connect(&dlg, &AssistantDialog::userSubmitted, [&](const QString &) { ++sends; });
        QObject::connect(&dlg, &AssistantDialog::stopRequested, [&] { ++stops; });
        QLineEdit *input = dlg.findChild<QLineEdit *>();
        QPushButton *send = dlg.findChild<QPushButton *>(QStringLiteral("m_send"));
        if (!send) {
            // objectName 未设则按文案找（空闲态恒「发送」）
            const auto btns = dlg.findChildren<QPushButton *>();
            for (QPushButton *b : btns)
                if (b->text() == QStringLiteral("发送"))
                    send = b;
        }
        if (!input || !send) {
            std::printf("[FAIL] 找不到输入框/发送钮\n");
            return 1;
        }
        input->setText(QStringLiteral("生成期间打好的草稿"));
        dlg.setBusy(true, QStringLiteral("作答中"));
        if (send->text() != QStringLiteral("暂停")) {
            std::printf("[FAIL] 忙碌时按钮应为「暂停」\n");
            return 1;
        }
        send->click(); // 第一击 = 暂停
        dlg.setBusy(false, QString());
        if (send->text() != QStringLiteral("发送")) {
            std::printf("[FAIL] 空闲时按钮应回「发送」\n");
            return 1;
        }
        send->click(); // 第二击落在保护窗内（<400ms）：不得误发草稿
        if (sends != 0 || stops != 1) {
            std::printf("[FAIL] 双击保护失效：sends=%d stops=%d\n", sends, stops);
            return 1;
        }
        QThread::msleep(450);
        send->click(); // 保护窗外：正常发送
        if (sends != 1 || !input->text().isEmpty()) {
            std::printf("[FAIL] 保护窗外应正常发送并清空草稿：sends=%d\n", sends);
            return 1;
        }
        std::printf("[PASS] 双击暂停保护（400ms 内不误发草稿，窗外正常发送）\n");
    }

    std::printf("assistant ui probe OK\n");
    return 0;
}
