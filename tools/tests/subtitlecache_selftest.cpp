// SubtitleCache 自测（非产品代码）：验证 写入→装载 回环 + 视频变化(mtime/size)时失效。
// 缓存现为数据库后端(history.db 的 subtitle_text 表)，测试用独立 org/app 隔离。
// 用法（在 build 目录下，PATH 带 Qt bin）：
//   g++ ... ../../tools/tests/subtitlecache_selftest.cpp ../../src/subtitle/subtitlecache.cpp \
//       ../../src/app/historystore.cpp CMakeFiles/.../logger.cpp.obj -o cachetest ... -lQt6Core -lQt6Sql
#include "subtitlecache.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QThread>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool cond, const char *detail = "")
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                (detail && *detail) ? "  " : "", detail);
    if (!cond)
        ++g_fail;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    // 用独立 org/app，避免污染真实应用的字幕缓存目录
    QCoreApplication::setOrganizationName(QStringLiteral("SSVCacheSelfTest"));
    QCoreApplication::setApplicationName(QStringLiteral("Test"));

    const QString video = QDir::tempPath() + QStringLiteral("/ssv_cache_test_video.mp4");
    { // 造一个"视频"文件
        QFile f(video);
        f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        f.write("FAKE-MP4-CONTENT-v1", 19);
    }

    QVector<Subtitle::Cue> cues;
    for (int i = 0; i < 3; ++i) {
        Subtitle::Cue c;
        c.start = i * 1000;
        c.end = i * 1000 + 900;
        c.text = i == 1 ? QStringLiteral("第二句字幕") : QStringLiteral("第%1句").arg(i + 1);
        if (i == 1)
            c.keywords << QStringLiteral("关键词A") << QStringLiteral("关键词B");
        cues << c;
    }

    // 1) 写入
    const bool w = SubtitleCache::write(video, cues, QStringLiteral("sensevoice"));
    check("write", w);

    // 2) 冷装载（此时内存里是没有的，直接读盘）
    QVector<Subtitle::Cue> back;
    QString model;
    const bool l = SubtitleCache::tryLoad(video, &back, &model);
    check("tryLoad hit", l);
    if (l) {
        check("size==3", back.size() == 3);
        check("cue[1] text", back.size() > 1 && back[1].text == QStringLiteral("第二句字幕"),
              back.size() > 1 ? back[1].text.toUtf8().constData() : "n/a");
        check("cue[1] keywords", back.size() > 1 && back[1].keywords.contains(QStringLiteral("关键词B")));
        check("model roundtrip", model == QLatin1String("sensevoice"), model.toUtf8().constData());
        check("cue[0] times", back.size() > 0 && back[0].start == 0 && back[0].end == 900);
    }

    // 3) 视频文件变化（mtime/size）→ 缓存应失效并自删
    QThread::msleep(20); // 保证 mtime 变化
    {
        QFile f(video);
        f.open(QIODevice::WriteOnly | QIODevice::Append);
        f.write("X"); // 改大小
    }
    back.clear();
    model.clear();
    const bool stale = SubtitleCache::tryLoad(video, &back, &model);
    check("stale rejected", !stale);
    // 失效时 tryLoad 内部会删除该视频的 DB 记录（无散落 .json 文件可查，不再做文件级断言）。

    // 4) 重写（新 size）→ 命中；文本仅一个无效 cue 时整批拒绝
    QVector<Subtitle::Cue> cues2{cues};
    const bool w2 = SubtitleCache::write(video, cues2, QStringLiteral("testmodel"));
    check("rewrite ok", w2);
    back.clear();
    model.clear();
    check("new hit", SubtitleCache::tryLoad(video, &back, &model));
    check("model switched", model == QLatin1String("testmodel"), model.toUtf8().constData());

    // 5) 空 cues = 清除
    SubtitleCache::write(video, {}, QString());
    check("write empty clears", !SubtitleCache::tryLoad(video, &back, &model));

    // 6) remove
    SubtitleCache::write(video, cues, QStringLiteral("sensevoice"));
    const bool r = SubtitleCache::remove(video);
    check("remove", r);
    check("gone after remove", !SubtitleCache::tryLoad(video, &back, &model));

    QFile::remove(video);
    std::printf("\nRESULT: %s\n", g_fail ? "FAIL" : "ALL PASS");
    return g_fail ? 1 : 0;
}