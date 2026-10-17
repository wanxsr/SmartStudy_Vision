// ===== 降噪副本缓存键指纹自测（离线，QtCore only）=====
// 校验的对象是 src/fx/denoisepreset.cpp 里真实的 denoisedCachePath（经 gen_denoise_key.sh 抽取）。
// 背景（2026-10-17 修复的 bug）：旧键只含 路径|大小|mtime，改降噪算法/强度/模型后
// 旧副本不失效——任务队列报"已有副本直接可用"、播放器照播旧副本，降噪设置形同虚设。
// 本自测锁死：档位/模型任一变化 → 键必变；无关配置（标准档下的模型）→ 键不变。
#include "denoise_key_inline.h"

#include <QRegularExpression>
#include <QTemporaryDir>

static int g_failed = 0;

static void expect(bool ok, const QString &what)
{
    if (ok) {
        printf("[PASS] %s\n", qPrintable(what));
    } else {
        printf("[FAIL] %s\n", qPrintable(what));
        ++g_failed;
    }
}

static QString keyFor(const QString &video)
{
    return DenoisePreset::denoisedCachePath(video);
}

static QString baseName(const QString &path)
{
    return QFileInfo(path).fileName();
}

int main()
{
    const QString video = QStringLiteral("V:/movies/lecture01.mp4");

    // 用例1：同配置同视频 → 键稳定
    const QString k1 = keyFor(video);
    expect(k1 == keyFor(video), "同配置同视频键稳定");

    // 用例2：键文件名形如 ssv_denoise_<16位hex>.mkv
    expect(QRegularExpression(QStringLiteral("^ssv_denoise_[0-9a-f]{16}\\.mkv$"))
               .match(baseName(k1))
               .hasMatch(),
           "键文件名 ssv_denoise_<16hex>.mkv：" + baseName(k1));

    // 用例3（核心回归）：强度变了键必须变（旧实现不变 → 旧副本永远被复用）
    DenoisePreset::g_mode = DenoisePreset::Mode::Standard;
    DenoisePreset::g_strength = DenoisePreset::Strength::Medium;
    DenoisePreset::g_model.clear();
    const QString stdMedium = keyFor(video);
    DenoisePreset::g_strength = DenoisePreset::Strength::Strong;
    expect(keyFor(video) != stdMedium, "标准档 中→强 键变化");

    // 用例4：算法变了键必须变
    DenoisePreset::g_mode = DenoisePreset::Mode::Ai; // 上例切到了标准档，这里切回 AI
    DenoisePreset::g_strength = DenoisePreset::Strength::Medium;
    DenoisePreset::g_model = QStringLiteral("X:/models/sh.rnnn");
    const QString aiMedium = keyFor(video);
    expect(aiMedium != stdMedium, "标准→AI 键变化");

    // 用例5：AI 档换模型文件键必须变
    DenoisePreset::g_model = QStringLiteral("X:/models/other.rnnn");
    expect(keyFor(video) != aiMedium, "AI 档模型路径变化键变化");

    // 用例6：AI 档模型缺失 vs 有模型键必须变（缺失回退标准档生成，副本不能与 AI 版混用）
    DenoisePreset::g_model.clear();
    expect(keyFor(video) != aiMedium, "AI 档模型缺失键变化");
    DenoisePreset::g_model = QStringLiteral("X:/models/sh.rnnn");

    // 用例7（语义）：标准档下模型路径不影响键（该档根本不用模型，不得虚报失效）
    DenoisePreset::g_mode = DenoisePreset::Mode::Standard;
    DenoisePreset::g_model = QStringLiteral("X:/models/whatever.rnnn");
    expect(keyFor(video) == stdMedium, "标准档下模型配置不影响键");

    // 用例8：AI 档模型文件 size/mtime 变化键必须变（模型文件被替换/更新）
    DenoisePreset::g_mode = DenoisePreset::Mode::Ai;
    const QString withModel = keyFor(video); // g_model 指向不存在的文件 → 无 size/mtime 段
    const QTemporaryDir dir;
    const QString realModel = dir.filePath(QStringLiteral("sh.rnnn"));
    {
        QFile f(realModel);
        f.open(QIODevice::WriteOnly);
        f.write("rnnoise-model-bytes", 17);
    }
    DenoisePreset::g_model = realModel;
    const QString withRealModel = keyFor(video);
    expect(withRealModel != withModel, "模型从不存在→存在键变化");
    QFile f(realModel);
    f.open(QIODevice::WriteOnly | QIODevice::Append);
    f.write("x", 1); // 追加一字节：size 与 mtime 都变
    f.close();
    expect(keyFor(video) != withRealModel, "模型文件内容变化键变化");

    // 用例9：不同视频键必不同（媒体三要素仍在键里）
    expect(keyFor(QStringLiteral("V:/movies/lecture02.mp4")) != keyFor(video),
           "不同视频键不同");

    printf(g_failed == 0 ? "\n全部用例通过\n" : "\n%d 个用例失败\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
