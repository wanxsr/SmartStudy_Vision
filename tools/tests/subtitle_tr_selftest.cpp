// ===== 字幕译文（双语）自测（非产品代码）=====
// 验证 2026-11-13 双语移植的存储层：Cue.translation 内存回环、toSrt 双语写出、
// SubtitleCache 成稿 JSON tr 键写读回环、无译文条目的单语兼容。
// 隔离 org/app（同 subtitlecache_selftest 配方），绝不触碰真实 history.db。
// 链接：subtitlestore.cpp + subtitlecache.cpp + historystore.cpp + logger.cpp.obj + 定向 moc
#include "subtitlecache.h"
#include "subtitlestore.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool cond, const QByteArray &detail = {})
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                detail.isEmpty() ? "" : "  ", detail.constData());
    if (!cond)
        ++g_fail;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("SSVTrSelfTest"));
    QCoreApplication::setApplicationName(QStringLiteral("Test"));

    // ---- 1) toSrt：有译文=两行，无译文=单行（inline 函数直接打）----
    QVector<Subtitle::Cue> cues;
    Subtitle::Cue bi;
    bi.start = 1000;
    bi.end = 3200;
    bi.text = QStringLiteral("So the complexity is O(n log n)");
    bi.translation = QStringLiteral("所以复杂度是 O(n log n)");
    Subtitle::Cue mono = bi;
    mono.translation.clear();
    mono.start = 4000; // 与双语条错开：存储按时间轴排序，同起点会让顺序翻转（测试造数教训）
    mono.end = 5000;
    cues << bi << mono;
    const QString srt = QString::fromUtf8(Subtitle::toSrt(cues));
    check("toSrt 双语两行", srt.contains(
                               QStringLiteral("So the complexity is O(n log n)\n所以复杂度是 O(n log n)")));
    check("toSrt 单语单行", srt.count(QStringLiteral("所以复杂度")) == 1,
          QStringLiteral("出现次数=%1").arg(srt.count(QStringLiteral("所以复杂度"))).toUtf8());

    // ---- 2) SubtitleStore 内存回环 + saveToSrt 落盘双语 ----
    SubtitleStore::instance().setCues(QStringLiteral("X:/selftest/video.mp4"), cues);
    const QVector<Subtitle::Cue> rt = SubtitleStore::instance().cues(QStringLiteral("X:/selftest/video.mp4"));
    check("store 回环 translation",
          rt.size() == 2 && rt.at(0).translation == QStringLiteral("所以复杂度是 O(n log n)")
              && rt.at(1).translation.isEmpty(),
          QStringLiteral("size=%1 tr0=[%2] tr1=[%3]")
              .arg(rt.size())
              .arg(rt.value(0).translation)
              .arg(rt.value(1).translation)
              .toUtf8());
    const QString srtPath = QCoreApplication::applicationDirPath()
                            + QStringLiteral("/selftest_bi.srt");
    SubtitleStore::instance().saveToSrt(QStringLiteral("X:/selftest/video.mp4"), srtPath);
    QFile f(srtPath);
    check("saveToSrt 写出", f.open(QIODevice::ReadOnly));
    const QByteArray bytes = f.readAll();
    f.close();
    QFile::remove(srtPath);
    check("saveToSrt 含译文行", bytes.contains("所以复杂度是 O(n log n)"));

    // ---- 3) 成稿缓存 tr 键写读回环（旧缓存无 tr = 单语，容忍）----
    const QString vp = QCoreApplication::applicationDirPath() + QStringLiteral("/selftest_v.mp4");
    {
        QFile v(vp);
        v.open(QIODevice::WriteOnly);
        v.write("fake");
    }
    check("cache write",
          SubtitleCache::write(vp, cues, QStringLiteral("sensevoice"), true, true, false));
    QVector<Subtitle::Cue> loaded;
    QString model;
    bool complete = false, recognized = false, polished = false;
    check("cache tryLoad", SubtitleCache::tryLoad(vp, &loaded, &model, &complete, &recognized,
                                                  &polished));
    check("cache tr 保真", loaded.size() == 2 && loaded.at(0).translation
                                                      == QStringLiteral("所以复杂度是 O(n log n)")
                                                      && loaded.at(1).translation.isEmpty());
    check("cache 状态位", complete && recognized && !polished && model == QStringLiteral("sensevoice"));

    // ---- 4) parseSrt 兼容：双语 srt 导入 = 两行并入 text（既有口径，不丢内容）----
    const QVector<Subtitle::Cue> parsed = Subtitle::parseSrt(bytes);
    check("parseSrt 双语并入 text",
          parsed.size() == 2 && parsed.at(0).text.contains(QStringLiteral("所以复杂度"))
              && parsed.at(1).text == QStringLiteral("So the complexity is O(n log n)"),
          QStringLiteral("size=%1 t0=[%2] t1=[%3]")
              .arg(parsed.size())
              .arg(parsed.value(0).text)
              .arg(parsed.value(1).text)
              .toUtf8());

    std::printf("\n%s（失败 %d 项）\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
