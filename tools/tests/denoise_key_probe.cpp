// ===== 降噪副本缓存键探针：对指定视频打印全部档位组合的真实键 =====
// 复用 gen_denoise_key.sh 抽取的真实 denoisedCachePath + MediaUtils::cacheKey
//（模型 size/mtime 由真实代码读取，不经手算）。用于把 %TEMP% 里的 ssv_denoise_*.mkv
// 反推回 视频×设置。用法: denoise_key_probe.exe <视频绝对路径>
#include "denoise_key_inline.h"

#include <cstdio>

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: denoise_key_probe <video>\n");
        return 2;
    }
    const QString video = QString::fromLocal8Bit(argv[1]);
    const char *strengths[] = { "light", "medium", "strong" };
    const DenoisePreset::Strength vals[] = { DenoisePreset::Strength::Light,
                                             DenoisePreset::Strength::Medium,
                                             DenoisePreset::Strength::Strong };
    for (int m = 0; m < 2; ++m) {
        DenoisePreset::g_mode = m == 0 ? DenoisePreset::Mode::Standard : DenoisePreset::Mode::Ai;
        for (int s = 0; s < 3; ++s) {
            DenoisePreset::g_strength = vals[s];
            DenoisePreset::g_model = m == 0 ? QString()
                                            : QStringLiteral(
                                                "D:/Project/qt-project/Knowledge_Mapping/tools/"
                                                "rnnoise/sh.rnnn");
            printf("%s/%s -> %s\n", m == 0 ? "standard" : "ai", strengths[s],
                   qPrintable(DenoisePreset::denoisedCachePath(video)));
        }
    }
    return 0;
}
