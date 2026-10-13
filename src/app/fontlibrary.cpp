#include "fontlibrary.h"

#include "devroot.h"
#include "logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QRegularExpression>

namespace FontLibrary {

namespace {

QStringList g_loadedFamilies; // 从内置字体文件注册出的族名
QString g_fontDir;            // 实际找到的字体目录

// 已知免费可商用字体（授权：SIL OFL / 厂商官方免费商用声明）
const QStringList &knownFreeFamilies()
{
    static const QStringList list = {
        QStringLiteral("Noto Sans CJK SC"),
        QStringLiteral("Noto Serif CJK SC"),
        QStringLiteral("Noto Sans SC"),
        QStringLiteral("Noto Serif SC"),
        QStringLiteral("思源黑体"),
        QStringLiteral("思源黑体 CN"),
        QStringLiteral("思源宋体"),
        QStringLiteral("思源宋体 CN"),
        QStringLiteral("Source Han Sans CN"),
        QStringLiteral("Source Han Serif CN"),
        QStringLiteral("霞鹜文楷"),
        QStringLiteral("LXGW WenKai"),
        QStringLiteral("LXGW WenKai GB"),
        QStringLiteral("阿里巴巴普惠体"),
        QStringLiteral("Alibaba PuHuiTi"),
        QStringLiteral("OPPO Sans"),
        QStringLiteral("MiSans"),
        QStringLiteral("HarmonyOS Sans SC"),
        QStringLiteral("文泉驿微米黑"),
        QStringLiteral("WenQuanYi Micro Hei"),
        QStringLiteral("得意黑"),
        QStringLiteral("Smiley Sans"),
    };
    return list;
}

// 旧白名单中的系统版权字体：方正/微软授权，本机显示无碍，烧进导出视频分发有侵权风险
const QStringList &riskyLegacyFamilies()
{
    static const QStringList list = {
        QStringLiteral("微软雅黑"),
        QStringLiteral("黑体"),
        QStringLiteral("宋体"),
        QStringLiteral("楷体"),
        QStringLiteral("仿宋"),
        QStringLiteral("Arial"),
        QStringLiteral("Segoe UI"),
    };
    return list;
}

} // namespace

void load()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList dirs = {
        QDir(appDir).absoluteFilePath(QStringLiteral("tools/fonts")),
        QDir::fromNativeSeparators(appDir + QStringLiteral("/../../tools/fonts")),
    };
    // 兜底：源码树（编译期注入，见 devroot.h）——exe 误落任何构建目录也能找到
    const QString devFonts = DevRoot::candidate(QStringLiteral("tools/fonts"));
    if (!devFonts.isEmpty())
        dirs << devFonts;
    for (const QString &dir : dirs) {
        QDir d(dir);
        if (!d.exists())
            continue;
        bool added = false;
        for (const QFileInfo &fi :
             d.entryInfoList({QStringLiteral("*.ttf"), QStringLiteral("*.otf")},
                             QDir::Files)) {
            const int id = QFontDatabase::addApplicationFont(fi.absoluteFilePath());
            if (id < 0) {
                Logger::instance().warn(
                    QStringLiteral("字体：注册失败 %1").arg(fi.fileName()));
                continue;
            }
            g_loadedFamilies += QFontDatabase::applicationFontFamilies(id);
            added = true;
        }
        if (added) {
            g_fontDir = QDir::fromNativeSeparators(dir);
            break; // 找到一个含字体的目录即止
        }
    }
    g_loadedFamilies.removeDuplicates();
    if (!g_loadedFamilies.isEmpty())
        Logger::instance().info(QStringLiteral("字体：内置免费字体已就绪（%1）")
                                    .arg(g_loadedFamilies.join(QStringLiteral(", "))));
    else
        Logger::instance().info(QStringLiteral(
            "字体：未找到内置字体(tools/fonts)，字幕将使用系统默认字体"));
}

QString defaultFamily()
{
    for (const QString &prefer :
         {QStringLiteral("Noto Sans CJK SC"), QStringLiteral("Source Han Sans CN"),
          QStringLiteral("思源黑体 CN"), QStringLiteral("思源黑体")})
        if (g_loadedFamilies.contains(prefer))
            return prefer;
    return g_loadedFamilies.isEmpty() ? QString() : g_loadedFamilies.first();
}

QString fontDir()
{
    return g_fontDir;
}

QStringList safeFamilies()
{
    QStringList out = g_loadedFamilies;
    const QStringList installed = QFontDatabase::families();
    for (const QString &f : knownFreeFamilies())
        if (installed.contains(f) && !out.contains(f))
            out << f;
    return out;
}

bool isRiskyLegacy(const QString &family)
{
    return riskyLegacyFamilies().contains(family, Qt::CaseInsensitive);
}

} // namespace FontLibrary
