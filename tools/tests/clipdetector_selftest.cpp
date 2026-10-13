// 断点检测数量控制自测（非产品代码）：验证本地「检测断点」不再切出几十个断点。
// 覆盖：关键词模式（同一话题 8s 内只记一次 / 上限抽稀 / 标签只记命中词）、
// 段落模式（空档阈值 2.5s / 最短小节 60s / 上限 30）。
// 用法见 tools/clipdetector_selftest.sh
#include "clipdetector.h"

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

// 造一段字幕：每句 3s，句间空档 gapMs
static QVector<Subtitle::Cue> makeCues(const QStringList &texts, qint64 gapMs = 500)
{
    QVector<Subtitle::Cue> cues;
    qint64 t = 1000;
    for (const QString &s : texts) {
        cues << Subtitle::Cue{t, t + 3000, s, {}};
        t += 3000 + gapMs;
    }
    return cues;
}

int main()
{
    // ---- 关键词模式 ----
    {
        // 同一话题被连续提及 5 次（句间 1s 空档）→ 只应记 1 个断点（合并成一次提及）
        QStringList texts;
        for (int i = 0; i < 5; ++i)
            texts << QStringLiteral("我们再强调一遍栈是后进先出的");
        const QVector<Clip> clips =
            detectKeywordClips(makeCues(texts, 1000), {QStringLiteral("栈")});
        check("关键词：连续提及合并为一次", clips.size() == 1,
              QStringLiteral("实际 %1 个").arg(clips.size()));
        check("关键词：标签只记命中的那个词",
              !clips.isEmpty() && clips.constFirst().label == QStringLiteral("栈"),
              clips.isEmpty() ? QString() : clips.constFirst().label);
        check("关键词：类型为 Keyword",
              !clips.isEmpty() && clips.constFirst().type == Clip::Keyword);
        check("关键词：断点落在话题开始处（首句）",
              !clips.isEmpty() && clips.constFirst().start == 1000,
              clips.isEmpty() ? QString() : QStringLiteral("start=%1").arg(clips.constFirst().start));
    }
    {
        // 中间插了别的内容再提同一关键词 → 算新的一次提及（两个断点）
        const QVector<Clip> clips = detectKeywordClips(
            makeCues({QStringLiteral("先讲栈的定义"), QStringLiteral("换个话题讲天气"),
                      QStringLiteral("回来说栈的应用")},
                     30000), // 每次间隔 30s，超过合并窗口
            {QStringLiteral("栈")});
        check("关键词：中间隔开再提算新断点", clips.size() == 2,
              QStringLiteral("实际 %1 个").arg(clips.size()));
    }
    {
        // 同一话题隔 30s 提一次、共 50 次 → 触发上限抽稀（关键词上限 40）
        QStringList texts;
        for (int i = 0; i < 50; ++i) {
            texts << QStringLiteral("这里讲栈的应用");
            // 中间插入无关句拉开时间，使相邻命中超过 8s
            for (int k = 0; k < 6; ++k)
                texts << QStringLiteral("这是无关的过渡内容");
        }
        const QVector<Clip> clips =
            detectKeywordClips(makeCues(texts, 500), {QStringLiteral("栈")});
        check("关键词：超过上限按时间抽稀到 40 个以内", clips.size() <= 40,
              QStringLiteral("实际 %1 个").arg(clips.size()));
        // 抽稀应覆盖全片：最后一个断点应在后 20% 时间范围内
        const qint64 total = makeCues(texts, 500).constLast().end;
        check("关键词：抽稀后仍覆盖到片尾",
              !clips.isEmpty() && clips.constLast().start > total * 8 / 10,
              QStringLiteral("末个断点 %1 / 全片 %2")
                  .arg(clips.isEmpty() ? 0 : clips.constLast().start)
                  .arg(total));
    }
    {
        // 未命中关键词 → 0 个
        const QVector<Clip> clips = detectKeywordClips(
            makeCues({QStringLiteral("今天天气不错")}), {QStringLiteral("栈")});
        check("关键词：未命中不产生断点", clips.isEmpty());
    }

    // ---- 段落模式（关键词留空） ----
    {
        // 每句间隔 3s（>=2.5s 空档）但小节不足 60s → 只应留下第一个 + 60s 之后的
        QStringList texts;
        for (int i = 0; i < 30; ++i)
            texts << QStringLiteral("第 %1 句内容").arg(i + 1);
        const QVector<Clip> clips = detectKeywordClips(makeCues(texts, 3000), {});
        // 每句间隔 6s（3s 正文 + 3s 空档），30 句约 180s → 最多 4 个（0/60/120/180s）
        check("段落：最短小节 60s 生效（不再每句一个）", clips.size() <= 4,
              QStringLiteral("实际 %1 个").arg(clips.size()));
        check("段落：类型为 Scene",
              !clips.isEmpty() && clips.constFirst().type == Clip::Scene);
        // 相邻段落断点至少隔 60s
        bool spacingOk = true;
        for (int i = 1; i < clips.size(); ++i)
            if (clips.at(i).start - clips.at(i - 1).start < 60000)
                spacingOk = false;
        check("段落：相邻断点间隔 >= 60s", spacingOk);
    }
    {
        // 空档只有 1s（低于 2.5s 阈值）→ 一个段落断点都不该切出来
        QStringList texts;
        for (int i = 0; i < 20; ++i)
            texts << QStringLiteral("第 %1 句内容").arg(i + 1);
        const QVector<Clip> clips = detectKeywordClips(makeCues(texts, 1000), {});
        check("段落：1s 小空档不切（阈值提到 2.5s）", clips.isEmpty(),
              QStringLiteral("实际 %1 个").arg(clips.size()));
    }
    {
        // 长视频：大量空档 → 上限 30
        QStringList texts;
        for (int i = 0; i < 300; ++i)
            texts << QStringLiteral("第 %1 句内容").arg(i + 1);
        const QVector<Clip> clips = detectKeywordClips(makeCues(texts, 4000), {});
        check("段落：上限 30 个以内", clips.size() <= 30,
              QStringLiteral("实际 %1 个").arg(clips.size()));
    }

    if (g_fail == 0)
        std::printf("\n全部用例通过\n");
    else
        std::printf("\n%d 个用例失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
