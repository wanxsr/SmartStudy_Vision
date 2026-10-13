// ===== SettingsDialog 桩（AI 助手云端探针专用）=====
// llm 组件（llmutils/knowledgeagent 等）为读在线 Key/模型名会 include 真的
// settingsdialog.h，那会拖入 VideoFx 等整条 UI 依赖。此桩只保留它们用到的
// AppSettings 静态读取器，直接读真实 QSettings（与主程序同一份 org=ZhiYing
// 存储），行为与真实现一致。编译时把本目录放在 -I 最前面
// （见 tools/tests/stubs/logger.h 同款约定）。
#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include <QSettings>
#include <QString>

class AppSettings
{
public:
    static QString llmApiKey() { return QSettings().value(QStringLiteral("llm/apiKey")).toString(); }
    static QString llmApiBase() { return QSettings().value(QStringLiteral("llm/apiBase")).toString(); }
    static QString llmApiModel() { return QSettings().value(QStringLiteral("llm/apiModel")).toString(); }
    static QString llamaCliPath() { return QSettings().value(QStringLiteral("llm/cli")).toString(); }
    static QString polishModelPath() { return QSettings().value(QStringLiteral("llm/polishModel")).toString(); }
};

#endif // SETTINGSDIALOG_H
