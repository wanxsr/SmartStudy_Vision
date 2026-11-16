// 探针/演示专用的 AppSettings 桩（声明来自主程序 src/app/settingsdialog.h）：
// 提供 llmutils/pdfocr 实际引用的 getter——**透读 QSettings**（org/app 由各探针
// 自设：pipeline_probe 用 ZhiYingProbe=空配置（不跑云端），literature_demo 用
// ZhiYing/ZhiYing=主程序真 Key（真实 LLM 演示））。
// 链接器指出的缺失符号照此补（同子项目 appsettings_compat 的确定性闭环约定）。
#include "settingsdialog.h"

#include <QSettings>
#include <QString>

namespace {

QString probeSetting(const char *key)
{
    QSettings s;
    return s.value(QLatin1String(key)).toString().trimmed();
}

} // namespace

namespace AppSettings {

QString llmApiBase() { return probeSetting("llm/apiBase"); }
QString llmApiKey() { return probeSetting("llm/apiKey"); }
QString llmApiModel() { return probeSetting("llm/apiModel"); }
QString llmApiVisionModel() { return probeSetting("llm/apiVisionModel"); }
QString visionApiBase() { return probeSetting("llm/visionApiBase"); }
QString visionApiKey() { return probeSetting("llm/visionApiKey"); }

} // namespace AppSettings
