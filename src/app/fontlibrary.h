// ===== 字体库：加载内置免费可商用字体（tools/fonts/），维护"安全字体"白名单 =====
// 版权背景：系统预装的微软雅黑/宋体/黑体/楷体等为方正/微软版权字体——
// 在本机播放显示没有问题，但**烧录进导出的视频再分发**属于字体嵌入使用，存在侵权风险。
// 因此字幕字体白名单只保留免费可商用字体（OFL/免费授权），内置 Noto Sans CJK SC
//（思源黑体同源，SIL OFL 1.1 授权，可随程序分发/嵌入视频），开箱即用。
#ifndef FONTLIBRARY_H
#define FONTLIBRARY_H

#include <QString>
#include <QStringList>

namespace FontLibrary {

// 启动时调用一次：把 tools/fonts/ 下的 .ttf/.otf 注册进 QFontDatabase。
// exe 旁与开发目录都会尝试，找到即止。注册后的族名经 defaultFamily()/safeFamilies() 暴露。
void load();

// 内置默认字体族名（如 "Noto Sans CJK SC"）；未成功加载返回空串
QString defaultFamily();

// 字幕字体目录（tools/fonts 绝对路径，导出烧录 subtitles 滤镜的 fontsdir 用）；找不到返回空串
QString fontDir();

// 安全白名单 = 内置字体 + 本机已安装的知名免费可商用字体（思源/霞鹜/阿里普惠等）
QStringList safeFamilies();

// 旧白名单里的系统版权字体（微软雅黑/宋体/黑体等）——导出烧录有侵权风险，已从选项移除
bool isRiskyLegacy(const QString &family);

} // namespace FontLibrary

#endif // FONTLIBRARY_H
