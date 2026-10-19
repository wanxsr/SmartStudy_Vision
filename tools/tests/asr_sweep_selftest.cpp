// ASR 孤儿文件清扫自测（非产品代码）：在真实系统临时目录造新旧两类文件，
// 验证 cleanupStaleTempArtifacts 只清超龄孤儿、不动新鲜文件。
// 覆盖：过期切片删除 / 新鲜切片保留 / 过期 .part 删除 / 新鲜 .part 保留。
// 用法见 tools/asr_sweep_selftest.sh
#include "asr_sweep_inline.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool ok)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        ++g_fail;
}

static QString makeFile(const QString &name, qint64 ageMs)
{
    const QString path = QDir::temp().filePath(name);
    QFile f(path);
    f.open(QIODevice::WriteOnly);
    f.write("probe");
    if (ageMs > 0) // 须在关闭前改时间（QFileDevice 实例方法）
        f.setFileTime(QDateTime::currentDateTime().addMSecs(-ageMs),
                      QFileDevice::FileModificationTime);
    f.close();
    return path;
}

int main()
{
    constexpr qint64 kHour = 3600 * 1000LL;
    // 每次跑先清掉上次可能残留的探针文件，保证断言起点干净
    for (const char *n : {"ssv_asr_slice_probetest_old.wav", "ssv_asr_slice_probetest_new.wav",
                          "ssv_asr_cache_probetest.wav.abc.part",
                          "ssv_asr_cache_probetest2.wav.abc.part"})
        QFile::remove(QString::fromLatin1(n));

    const QString oldSlice = makeFile(QStringLiteral("ssv_asr_slice_probetest_old.wav"), 7 * kHour);
    const QString newSlice = makeFile(QStringLiteral("ssv_asr_slice_probetest_new.wav"), 0);
    const QString oldPart = makeFile(QStringLiteral("ssv_asr_cache_probetest.wav.abc.part"),
                                     25 * kHour);
    const QString newPart = makeFile(QStringLiteral("ssv_asr_cache_probetest2.wav.abc.part"), 0);

    cleanupStaleTempArtifacts();

    check("过期切片(7h)：删除", !QFileInfo::exists(oldSlice));
    check("新鲜切片(0h)：保留", QFileInfo::exists(newSlice));
    check("过期半截缓存(25h)：删除", !QFileInfo::exists(oldPart));
    check("新鲜半截缓存(0h)：保留", QFileInfo::exists(newPart));

    // 收尾：清掉本次的保留组
    QFile::remove(newSlice);
    QFile::remove(newPart);

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 项失败\n", g_fail);
    return 1;
}
