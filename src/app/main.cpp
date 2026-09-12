#include "fontlibrary.h"
#include "mainwindow.h"

#include <QApplication>
#include <QLibraryInfo>
#include <QTranslator>

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    // 设置组织/应用名，保证 QSettings 有确定的持久化路径
    QCoreApplication::setOrganizationName(QStringLiteral("SmartStudyVision"));
    QCoreApplication::setApplicationName(QStringLiteral("SmartStudy_Vision"));

    // 加载内置免费可商用字体（tools/fonts/，思源黑体系），字幕默认字体与版权安全的基石
    FontLibrary::load();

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
    return a.exec();
}
