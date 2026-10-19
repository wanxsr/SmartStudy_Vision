// 探针专用 AppSettings 桩：只实现 llmutils.cpp 引用的 4 个方法（避免整链 settingsdialog）。
// 直接声明同签名函数（namespace AppSettings），不包含 settingsdialog.h（其牵扯 QtGui/整 UI）。
// Key/模型/端点可经环境变量覆盖，便于探针脱离注册表运行。
#include <QString>
#include <QtGlobal>

namespace AppSettings {

QString llamaCliPath() { return {}; }

QString llmApiBase()
{
    return qEnvironmentVariable("PROBE_API_BASE");
}

QString llmApiKey()
{
    return qEnvironmentVariable("PROBE_API_KEY");
}

QString llmApiModel()
{
    const QString m = qEnvironmentVariable("PROBE_API_MODEL");
    return m.isEmpty() ? QStringLiteral("glm-4-flash-250414") : m;
}

} // namespace AppSettings
