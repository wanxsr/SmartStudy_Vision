// ===== 子项目侧的 AppSettings 实现（声明来自主程序 src/app/settingsdialog.h）=====
//        settingsdialog.cpp 是主程序的 GUI 实现体（依赖控件/字体库/主题），子项目不编译它；
//        这里按「同键名 + 同默认值」重写字幕管线真正会读到的 getter。
//        键名与主程序同构，但读写走子项目**独立**的 QSettings 命名空间（org=ZhiYing /
//        app=ZhiYingSub，见 main.cpp）——与知映主程序的配置互不干扰；首次运行由
//        migrateConfigSnapshotOnce() 从主程序单向快照必要配置，此后各自独立。
//        签名由 settingsdialog.h 的声明约束；主程序管线代码新增读取项时，链接器会直接
//        指出缺失符号，照 settingsdialog.cpp 补实现即可（确定性闭环）。
//        （llamaCliPath/polishModelPath 已随本地校对通道移除——2026-11-10）
#include "settingsdialog.h"

#include "apiconfigstore.h"

#include <QColor>
#include <QSettings>
#include <QString>
#include <QStringList>

namespace AppSettings {

QString ffmpegPath()
{
    QSettings s;
    return s.value(QStringLiteral("ffmpeg/path")).toString();
}

QString asrEngine()
{
    QSettings s;
    const QString v = s.value(QStringLiteral("asr/engine")).toString().trimmed();
    return v.isEmpty() ? QStringLiteral("auto") : v;
}

QString senseVoiceModelPath()
{
    QSettings s;
    return s.value(QStringLiteral("asr/model")).toString().trimmed();
}

QString senseVoiceTokensPath()
{
    QSettings s;
    return s.value(QStringLiteral("asr/tokens")).toString().trimmed();
}

int asrSpeechGateDb()
{
    QSettings s;
    const int v = s.value(QStringLiteral("asr/speechGateDb"), -30).toInt();
    // 只允许三档，手改注册表出界时归位默认（与主程序同规则）
    return v >= -20 ? -20 : v <= -40 ? -40 : -30;
}

QString asrLanguage()
{
    QSettings s;
    const QString lang =
        s.value(QStringLiteral("asr/language"), QStringLiteral("auto")).toString().trimmed();
    static const QStringList kAllowed = {QStringLiteral("auto"), QStringLiteral("zh"),
                                         QStringLiteral("en"), QStringLiteral("ja"),
                                         QStringLiteral("ko")};
    return kAllowed.contains(lang, Qt::CaseInsensitive) ? lang.toLower()
                                                        : QStringLiteral("auto");
}

QString llmApiBase()
{
    // 在线 API 三项（地址/Key/模型名）的唯一数据源 = 用户在「API 设置…」保存的
    // SQLite 本地库（apiconfigstore）——不设隐藏默认值，工具只用用户显式保存的值
    return ApiConfigStore::load().base;
}

QString llmApiKey()
{
    return ApiConfigStore::load().key;
}

QString llmApiModel()
{
    return ApiConfigStore::load().model;
}

QString llmApiVisionModel()
{
    QSettings s;
    return s.value(QStringLiteral("llm/apiVisionModel")).toString().trimmed();
}

QString visionApiBase()
{
    // 视觉端点独立配置（LlmUtils::visionChatEndpoint 读），空=回退 llmApiBase
    QSettings s;
    return s.value(QStringLiteral("llm/visionApiBase")).toString().trimmed();
}

QString visionApiKey()
{
    // 视觉 Key 独立配置（LlmUtils::visionApiKey 读），空=回退 llmApiKey
    QSettings s;
    return s.value(QStringLiteral("llm/visionApiKey")).toString().trimmed();
}

} // namespace AppSettings
