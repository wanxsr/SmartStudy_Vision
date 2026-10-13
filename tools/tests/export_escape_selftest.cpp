// ===== 导出滤镜路径转义自测（离线）=====
// 校验的是从 src/export/exportdialog.cpp 抽出的真实转义实现。
// 背景（实测踩坑）：subtitles 滤镜的 filename 要过 ffmpeg filtergraph 两层解析，
// 盘符冒号必须双层转义（\\:）；fontsdir 走引号包裹路径，引号内单层转义（\:）。
// 单层/双层用反即出现 "Error applying option 'original_size'" 一类的必失败导出。
#include "export_escape_inline.h"

#include <QCoreApplication>
#include <QString>
#include <iostream>

static int g_failed = 0;

static void check(const char *name, const QString &got, const QString &want)
{
    if (got == want) {
        std::cout << "[PASS] " << name << "\n";
    } else {
        ++g_failed;
        std::cout << "[FAIL] " << name << "\n  got : " << got.toStdString()
                  << "\n  want: " << want.toStdString() << "\n";
    }
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // ---- escapeFilterPath（裸值，双层转义）----
    // 盘符冒号：':' → '\\:'（filtergraph 消费一层后还剩一层给选项解析）
    check("drive double escape", escapeFilterPath(QStringLiteral("C:/x/a.srt")),
          QString::fromUtf8("C\\\\:/x/a.srt"));
    // 反斜杠路径先统一成正斜杠
    check("backslash normalized", escapeFilterPath(QString::fromUtf8("C:\\Users\\a b.srt")),
          QString::fromUtf8("C\\\\:/Users/a b.srt"));
    // 无盘符的相对路径不受影响
    check("no drive untouched", escapeFilterPath(QStringLiteral("tmp/sub/a.srt")),
          QStringLiteral("tmp/sub/a.srt"));
    // 多个冒号都转义
    check("multiple colons", escapeFilterPath(QStringLiteral("C:/a:b.srt")),
          QString::fromUtf8("C\\\\:/a\\\\:b.srt"));

    // ---- escapeFilterPathQuoted（引号内，单层转义）----
    check("quoted single escape", escapeFilterPathQuoted(QStringLiteral("C:/x/a.srt")),
          QString::fromUtf8("C\\:/x/a.srt"));
    check("quoted backslash normalized",
          escapeFilterPathQuoted(QString::fromUtf8("D:\\tools\\fonts")),
          QString::fromUtf8("D\\:/tools/fonts"));
    // 引号内双层转义反而失败（历史坑）：确保没有过度转义
    check("quoted not over-escaped", escapeFilterPathQuoted(QStringLiteral("C:/f")),
          QString::fromUtf8("C\\:/f"));

    if (g_failed > 0) {
        std::cout << g_failed << " case(s) FAILED\n";
        return 1;
    }
    std::cout << "all export escape cases passed\n";
    return 0;
}
