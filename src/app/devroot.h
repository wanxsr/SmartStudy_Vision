// ===== 开发期源码根目录兜底：exe 不论落在哪个构建目录都能回源码树找 tools/ =====
// 背景：Qt Creator 的构建目录可能误配到旧路径（如 SmartStudy_Vision），exe 落在
// 没有 tools/ 的目录里，exe 相对候选（../../tools/…）全落空 → 字体/SenseVoice/
// AI 校对"找不到模型文件"的假故障。
// CMake 把源码根注入宏 ZHIYING_DEV_ROOT（见 CMakeLists.txt），各定位器把它作为
// 最低优先级候选：发布机上该路径不存在，候选自动失效，无副作用。
#pragma once

#include <QDir>
#include <QString>

#ifdef ZHIYING_DEV_ROOT
// 两级 stringify：把 -DZHIYING_DEV_ROOT=D:/... 的宏值变成字符串字面量
#define ZHIYING_DEV_ROOT_STR_(x) #x
#define ZHIYING_DEV_ROOT_STR(x) ZHIYING_DEV_ROOT_STR_(x)
#endif

namespace DevRoot {

// 源码树内相对路径（如 "tools/llama"）的绝对路径；目录存在才返回，否则空串
inline QString candidate(const QString &relative)
{
#ifdef ZHIYING_DEV_ROOT
    const QDir d(QDir(QString::fromUtf8(ZHIYING_DEV_ROOT_STR(ZHIYING_DEV_ROOT)))
                     .absoluteFilePath(relative));
    return d.exists() ? d.absolutePath() : QString();
#else
    Q_UNUSED(relative);
    return QString();
#endif
}

} // namespace DevRoot
