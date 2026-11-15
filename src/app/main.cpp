#include "fontlibrary.h"
#include "asrengine.h"
#include "logger.h"
#include "mainwindow.h"
#include "remaster.h"
#include <QtConcurrent>
#include "protocollink.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLibraryInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QTranslator>

namespace {

// 清理历史遗留的失效配置键：whisper 引擎已删除、内容总结/AI 断点已改云端、7B 模型已移除，
// 这些键不再被读写，删掉避免注册表/配置文件里残留无用项。幂等，每次启动执行一次即可。
void cleanupLegacySettings()
{
    QSettings s;
    for (const char *k : {"llm/summaryModel", "llm/detectModel", "llm/provider",
                          "llm/cli", "llm/polishModel", // 校对本地通道已移除（2026-11-10）
                          "whisper/cli", "whisper/model", "whisper/useVad",
                          "ui/panelExpanded", "enhance/pinVivid", "enhance/pinDenoise",
                          "enhance/pinTone", "enhance/pinSharpen", "subtitle/engine",
                          "assistant/alwaysOnTop"}) { // 助手窗已无置顶（2026-10-17 永远合并单窗）
        s.remove(QString::fromLatin1(k));
    }
}

// 旧标识（org=SmartStudyVision / app=SmartStudy_Vision）下的 history.db 迁移到新标识
// ZhiYing。仅在新目录缺库时复制一次；旧目录保留不删，避免迁移失败丢数据。
// 须在 HistoryStore 单例首次访问前执行。
void migrateLegacyHistoryDb()
{
    const QString newDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    // 旧库在 Roaming 下；Windows 的 Roaming 根即 %APPDATA%，
    // 不能用 GenericDataLocation（Windows 上是 AppData/Local）推导。
    const QString legacyRoot = qEnvironmentVariable("APPDATA");
    if (legacyRoot.isEmpty())
        return;
    const QString legacyDb = legacyRoot
        + QStringLiteral("/SmartStudyVision/SmartStudy_Vision/history.db");
    const QString newDb = newDir + QStringLiteral("/history.db");
    if (!QFile::exists(legacyDb) || QFile::exists(newDb))
        return;
    if (!QDir().mkpath(newDir))
        return;
    if (QFile::copy(legacyDb, newDb))
        qInfo() << "历史数据已迁移：" << legacyDb << " -> " << newDb;
    else
        qWarning() << "历史数据迁移失败：" << legacyDb << " -> " << newDb;
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    // 设置组织/应用名（显示名「知映」对应内部标识 ZhiYing），
    // QSettings 注册表路径与 AppData 下的 history.db 均依赖这两个值。
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    // 日志落盘（<AppData>/logs/zhiying.log）：发布版无控制台，识别失败/切片失败等
    // 引擎级原因只有日志里才有，必须先于一切业务逻辑安装
    Logger::initFileLogging();
    cleanupLegacySettings();
    migrateLegacyHistoryDb();
    // ASR 孤儿文件清扫（临时目录切片/半截缓存 + SenseVoice 模型目录遗留切片）：
    // 崩溃/断电留下的这些文件没人再删，幂等地在启动时清一次
    asrStartupCleanup();

    // zhiying:// 协议（Obsidian 卡片的时间戳跳转回本程序）：注册进 HKCU（幂等）；
    // 若本进程是被协议唤起的第二实例（命令行带链接且已有实例在跑），转发后直接退出。
    // 普通双击启动不转发、不加单实例限制——行为与从前完全一致。
    // 用 QApplication::arguments()（Unicode）而非 argv：未编码的中文链接走 ANSI argv 会乱码。
    QString bootJumpUrl;
    const QStringList args = a.arguments();
    for (const QString &argStr : args.mid(1)) {
        if (argStr.startsWith(QStringLiteral("zhiying://"), Qt::CaseInsensitive)) {
            if (ProtocolLink::forwardToRunningInstance(argStr))
                return 0; // 已转发给运行中的实例：本进程使命结束
            bootJumpUrl = argStr; // 无运行实例：本实例启动后自行处理
            break;
        }
    }
    ProtocolLink::registerProtocol();

    // 加载内置免费可商用字体（tools/fonts/，思源黑体系），字幕默认字体与版权安全的基石
    FontLibrary::load();
    // 硬件能力预热（画质审计 Bug5）：NVENC/Vulkan 探针后台先跑，GUI 首调不阻塞
    (void)QtConcurrent::run([] { Remaster::warmupHardwareProbes(); });

    // 加载 Qt 自带的简体中文翻译，让 QColorDialog 等系统对话框显示中文
    // 优先用 exe 旁的 translations 目录（便于发布），回退到 Qt 安装目录
    auto *qtTr = new QTranslator(&a);
    const QStringList trDirs{
        QCoreApplication::applicationDirPath() + QStringLiteral("/translations"),
        QLibraryInfo::path(QLibraryInfo::TranslationsPath)};
    for (const QString &dir : trDirs) {
        if (qtTr->load(QLocale(QLocale::Chinese, QLocale::China), QStringLiteral("qt"),
                       QStringLiteral("_"), dir)) {
            a.installTranslator(qtTr);
            break;
        }
    }

    MainWindow w;
    w.show();
    // 主实例开始接收后续协议唤起转发；并处理随本次启动携带的跳转链接
    ProtocolLink::startServer([&w](const QString &url) { w.openJumpUrl(url); });
    if (!bootJumpUrl.isEmpty())
        w.openJumpUrl(bootJumpUrl);
    return a.exec();
}
