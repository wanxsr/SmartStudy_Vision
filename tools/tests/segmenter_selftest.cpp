// 分段融合自测（非产品代码）：验证 SegmentFusion::fuse 的边界合并优先级、
// 短段并邻、长段按场景点再切、间隙段丢弃、标签/关键词归段等规则。
// 纯函数无 IO，只链 QtCore。用法见 tools/segmenter_selftest.sh
#include "segmenter.h"

#include <QCoreApplication>
#include <QString>
#include <QVector>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool cond, const QString &detail = QString())
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                detail.isEmpty() ? "" : "  ", detail.toUtf8().constData());
    if (!cond)
        ++g_fail;
}

static Subtitle::Cue mkCue(qint64 startMs, const QString &text,
                           const QStringList &keywords = {})
{
    Subtitle::Cue c;
    c.start = startMs;
    c.end = startMs + 2000;
    c.text = text;
    c.keywords = keywords;
    return c;
}

// 在 [fromMs, toMs) 每 5 秒一条字幕（保证任意边界切开的段都有内容）
static QVector<Subtitle::Cue> denseCues(qint64 fromMs, qint64 toMs)
{
    QVector<Subtitle::Cue> out;
    for (qint64 t = fromMs; t < toMs; t += 5000)
        out << mkCue(t, QStringLiteral("讲解内容"));
    return out;
}

static Clip mkClip(qint64 start, Clip::Type type, const QString &label)
{
    Clip c;
    c.start = start;
    c.end = 0;
    c.type = type;
    c.label = label;
    return c;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);

    // T1 无字幕 → 空
    {
        const auto segs = SegmentFusion::fuse({}, {mkClip(60000, Clip::Manual, "手动断点")}, 600000);
        check("T1 无字幕返回空", segs.isEmpty());
    }

    // T2 无断点 → 整片一段
    {
        const auto segs = SegmentFusion::fuse(denseCues(0, 600000), {}, 600000);
        check("T2 无断点整片一段", segs.size() == 1 && segs.first().startMs == 0
                                        && segs.first().endMs == 600000,
              QStringLiteral("size=%1").arg(segs.size()));
    }

    // T3 手动断点切段
    {
        QVector<Clip> clips{mkClip(180000, Clip::Manual, "手动断点")};
        const auto segs = SegmentFusion::fuse(denseCues(0, 600000), clips, 600000);
        check("T3 手动断点切两段",
              segs.size() == 2 && segs.at(0).endMs == 180000 && segs.at(1).startMs == 180000,
              QStringLiteral("size=%1").arg(segs.size()));
    }

    // T4 时间接近(<5s)的边界合并为一个，保留高优先级（手动 > 关键词）
    {
        QVector<Clip> clips{mkClip(180000, Clip::Manual, "手动断点"),
                            mkClip(182000, Clip::Keyword, "栈")};
        const auto segs = SegmentFusion::fuse(denseCues(0, 600000), clips, 600000);
        check("T4 相邻边界合并为两段", segs.size() == 2,
              QStringLiteral("size=%1").arg(segs.size()));
        if (segs.size() == 2)
            check("T4 合并后保留手动断点位置", segs.at(0).endMs == 180000,
                  QStringLiteral("end=%1").arg(segs.at(0).endMs));
    }

    // T5 短段并入相邻段（边界造成 30s 的段被吸收）
    {
        QVector<Clip> clips{mkClip(30000, Clip::Manual, "a"), mkClip(90000, Clip::Manual, "b"),
                            mkClip(150000, Clip::Manual, "c")};
        const auto segs = SegmentFusion::fuse(denseCues(0, 240000), clips, 240000);
        bool allLong = true;
        for (const auto &s : segs)
            if (s.endMs - s.startMs < 60000)
                allLong = false;
        check("T5 短段并入邻段（全部 ≥1 分钟）", segs.size() == 3 && allLong,
              QStringLiteral("size=%1").arg(segs.size()));
    }

    // T6 只有"场景切换"点不切主段（次级边界不直接分段；4 分钟片子未超 5 分钟）
    {
        QVector<Clip> clips{mkClip(120000, Clip::Scene, "场景切换"),
                            mkClip(180000, Clip::Scene, "场景切换")};
        const auto segs = SegmentFusion::fuse(denseCues(0, 240000), clips, 240000);
        check("T6 场景点不直接切段", segs.size() == 1,
              QStringLiteral("size=%1").arg(segs.size()));
    }

    // T7 超 5 分钟的长段按场景点再切（贪心保证切后每段 ≥1 分钟）
    {
        QVector<Clip> clips{mkClip(200000, Clip::Scene, "场景切换"),
                            mkClip(260000, Clip::Scene, "场景切换"),
                            mkClip(500000, Clip::Scene, "场景切换")};
        const auto segs = SegmentFusion::fuse(denseCues(0, 720000), clips, 720000);
        check("T7 长段被场景点切成 4 段", segs.size() == 4,
              QStringLiteral("size=%1").arg(segs.size()));
        bool allLong = true;
        for (const auto &s : segs)
            if (s.endMs - s.startMs < 60000)
                allLong = false;
        check("T7 切后每段仍 ≥1 分钟", allLong);
    }

    // T8 段内标签与用户标注关键词归段
    {
        QVector<Subtitle::Cue> cues;
        cues << denseCues(0, 120000);
        cues << mkCue(120000, QStringLiteral("讲二叉树"), {QStringLiteral("二叉树")});
        cues << denseCues(125000, 300000);
        QVector<Clip> clips{mkClip(120000, Clip::Manual, "重点A")};
        const auto segs = SegmentFusion::fuse(cues, clips, 300000);
        check("T8 切两段", segs.size() == 2, QStringLiteral("size=%1").arg(segs.size()));
        if (segs.size() == 2) {
            check("T8 断点标签归入第二段",
                  segs.at(1).userLabels.contains(QStringLiteral("重点A")));
            check("T8 用户关键词归入第二段",
                  segs.at(1).keywords.contains(QStringLiteral("二叉树")));
        }
    }

    // T9 无字幕的间隙段被丢弃（片尾无人声不产卡）
    {
        QVector<Subtitle::Cue> cues = denseCues(0, 300000);
        QVector<Clip> clips{mkClip(300000, Clip::Manual, "手动断点")};
        const auto segs = SegmentFusion::fuse(cues, clips, 600000);
        check("T9 尾部空段被丢弃", segs.size() == 1 && segs.first().endMs == 300000,
              QStringLiteral("size=%1 end=%2")
                  .arg(segs.size())
                  .arg(segs.isEmpty() ? -1 : segs.first().endMs));
    }

    // T10 段落空档断点（Scene 非"场景切换"标签）是主边界
    {
        QVector<Clip> clips{mkClip(180000, Clip::Scene, "段落断点")};
        const auto segs = SegmentFusion::fuse(denseCues(0, 600000), clips, 600000);
        check("T10 段落断点是主边界", segs.size() == 2,
              QStringLiteral("size=%1").arg(segs.size()));
    }

    std::printf("\n%d 项失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
