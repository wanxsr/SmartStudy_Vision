// ===== 子项目「知映字幕」入口：拖入视频 → 抓音频 → SenseVoice 识别 → AI 优化 → 同名 .srt =====
//        与主程序「知映」同仓库子项目（subprojects/subtitletool），复用主源码树的字幕管线。
#include "dropwindow.h"

#include "apiconfigstore.h"
#include "asrengine.h"
#include "fontlibrary.h"
#include "logger.h"
#include "processregistry.h"

#include <QApplication>
#include <QFileInfo>
#include <QSettings>

namespace {

// 在线 API 配置迁移（落 SQLite，见 apiconfigstore）：
//   0) 旧版遗留搬移：本地通道时期 llm 三键存过 QSettings（首次快照/手改），
//      新版本唯一数据源是 SQLite——库为空且 QSettings 有值时搬入，并清掉
//      QSettings 副本（单一数据源，避免两处并存读谁都不确定）
//   1) 首次运行单向快照（marker 幂等）：asr 五键 → QSettings；llm 三键 → SQLite
//      （仅库为空时写，绝不覆盖用户已在对话框保存的值）。只读主程序、只写自己，
//      此后两边各自修改互不同步
void migrateConfigSnapshotOnce()
{
    QSettings own;

    // ---- 0) QSettings → SQLite 的一次性搬移 ----
    ApiConfigStore::Config c = ApiConfigStore::load();
    if (c.isEmpty()) {
        const QString k = own.value(QStringLiteral("llm/apiKey")).toString().trimmed();
        const QString b = own.value(QStringLiteral("llm/apiBase")).toString().trimmed();
        const QString m = own.value(QStringLiteral("llm/apiModel")).toString().trimmed();
        if (!k.isEmpty() || !b.isEmpty() || !m.isEmpty()) {
            ApiConfigStore::save(b, k, m);
            own.remove(QStringLiteral("llm/apiKey"));
            own.remove(QStringLiteral("llm/apiBase"));
            own.remove(QStringLiteral("llm/apiModel"));
            Logger::instance().info(QStringLiteral(
                "已将旧 QSettings 中的在线 API 配置迁入本地 SQLite（apiconfig.db）"));
        }
    }

    // ---- 1) 首次运行快照 ----
    if (own.value(QStringLiteral("subtool/configMigrated")).toBool())
        return;
    own.setValue(QStringLiteral("subtool/configMigrated"), true);
    QSettings mainApp(QStringLiteral("ZhiYing"), QStringLiteral("ZhiYing"));
    int copied = 0;
    static const QStringList kAsrKeys = {
        QStringLiteral("asr/engine"),   QStringLiteral("asr/model"),
        QStringLiteral("asr/tokens"),   QStringLiteral("asr/speechGateDb"),
        QStringLiteral("asr/language"),
    };
    for (const QString &k : kAsrKeys) {
        const QVariant v = mainApp.value(k);
        if (v.isValid() && !v.toString().trimmed().isEmpty()) {
            own.setValue(k, v);
            ++copied;
        }
    }
    // llm 三键 → SQLite（库仍空才写；用户已在对话框保存的值绝不覆盖）
    c = ApiConfigStore::load();
    if (c.isEmpty()) {
        const QString key = mainApp.value(QStringLiteral("llm/apiKey")).toString().trimmed();
        const QString base = mainApp.value(QStringLiteral("llm/apiBase")).toString().trimmed();
        const QString model = mainApp.value(QStringLiteral("llm/apiModel")).toString().trimmed();
        if (!key.isEmpty() || !base.isEmpty() || !model.isEmpty()) {
            ApiConfigStore::save(base, key, model);
            ++copied;
        }
    }
    if (copied > 0)
        Logger::instance().info(QStringLiteral(
            "已从知映主程序快照 %1 项配置（单向，此后两边独立互不同步）").arg(copied));
}

// 之前的默认值回填（用户定案 2026-11-11）：地址/模型名为空时填回智谱端点与
// glm-4-flash-250414——作为**实际值**写进 SQLite（对话框可见可改），不是隐藏兜底；
// Key 永不自动填（必须是用户自己的）；已保存的非空值绝不覆盖。
void seedPreviousApiDefaults()
{
    const ApiConfigStore::Config c = ApiConfigStore::load();
    if (!c.base.isEmpty() && !c.model.isEmpty())
        return;
    constexpr auto kBase = "https://open.bigmodel.cn/api/paas/v4";
    constexpr auto kModel = "glm-4-flash-250414";
    ApiConfigStore::save(c.base.isEmpty() ? QString::fromUtf8(kBase) : c.base,
                         c.key,
                         c.model.isEmpty() ? QString::fromUtf8(kModel) : c.model);
    Logger::instance().info(QStringLiteral(
        "已回填默认 API 地址/模型名（智谱 GLM；Key 不变，仍以已保存的为准）"));
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    // 子项目独立身份：org 沿用厂商名 ZhiYing，app 单独为 ZhiYingSub——
    // 注册表配置（HKCU\Software\ZhiYing\ZhiYingSub）、AppData 数据目录（日志等）
    // 都与知映主程序（ZhiYing\ZhiYing）完全区分，互不读写。
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYingSub"));

    // 日志落子项目自己的数据目录（<AppData>/ZhiYing/ZhiYingSub/logs/zhiying.log），
    // 与主程序日志分离（识别/切片失败的引擎级原因只有日志里有）
    Logger::initFileLogging();

    // 首次运行：从知映单向快照必要配置（在线 API Key 等），此后独立
    migrateConfigSnapshotOnce();
    // 地址/模型名为空时回填之前的默认值（智谱 GLM；已保存的非空值不动）
    seedPreviousApiDefaults();

    // 注册内置免费可商用字体（思源黑体，tools/fonts/，移植自主项目）：
    // 烧录字体下拉的默认项 + fontsdir（烧录/预览滤镜按 FontName 匹配烧进画面）
    FontLibrary::load();

    // ASR 孤儿文件清扫（与主程序同约定：崩溃遗留的窗口切片/半截缓存，幂等。
    // 临时目录里的音频缓存按"路径|大小|mtime"命名、与配置命名空间无关，天然通用）
    asrStartupCleanup();

    DropWindow w;
    w.show();

    // 命令行传入的视频（把文件拖到 exe 图标上 = argv 带路径）直接入队
    QStringList argFiles;
    const QStringList args = app.arguments().mid(1);
    for (const QString &a : args) {
        const QFileInfo fi(a);
        if (fi.isFile())
            argFiles << fi.absoluteFilePath();
    }
    if (!argFiles.isEmpty())
        w.enqueueFiles(argFiles);

    // 退出收尾：停管线（作废在途回调 + 引擎 requestCancel），主循环退出后再统一补杀
    // 仍在本线程运行的 ffmpeg/llama-server 等子进程，防孤儿进程占 CPU
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &w, &DropWindow::shutdown);
    const int rc = app.exec();
    ProcessRegistry::killAll();
    return rc;
}
