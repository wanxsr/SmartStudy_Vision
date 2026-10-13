// ===== 知识点抽取解析自测（离线，不联网）=====
// 校验 KnowledgeExtractor 的三段解析：取时间戳 → 材料行编号 → 「行号. 知识点 | 别名」回解。
// 函数体由 tools/knowledge_selftest.sh 用 awk 从 src/llm/knowledgeextractor.cpp 原样抽出，
// 这里只提供 Subtitle::Cue / KnowledgePoint / SourceLine 三个类型的替身。
#include "knowledge_parsers_inline.h"

#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdio>

using namespace Extracted;

static int g_pass = 0;
static int g_fail = 0;

static void check(bool ok, const char *name, const QString &detail = QString())
{
    if (ok) {
        ++g_pass;
        return;
    }
    ++g_fail;
    std::printf("FAIL  %s%s%s\n", name, detail.isEmpty() ? "" : "  — ", qPrintable(detail));
}

static QString aliasesOf(const KnowledgePoint &p)
{
    return p.aliases.join(QLatin1Char('/'));
}

int main()
{
    // ---------- 1. takeTime：时间戳识别与剥离 ----------
    {
        QString l = QStringLiteral("[00:01:23] 讲了多模态");
        const qint64 ms = takeTime(&l);
        check(ms == 83000, "takeTime H:MM:SS → ms", QString::number(ms));
        check(l.trimmed() == QStringLiteral("讲了多模态"), "takeTime 剥离后剩正文", l.trimmed());
    }
    {
        QString l = QStringLiteral("[12:34] 第一题");
        const qint64 ms = takeTime(&l);
        check(ms == 754000, "takeTime MM:SS → ms", QString::number(ms));
    }
    {
        QString l = QStringLiteral("这一行没有时间");
        check(takeTime(&l) == -1, "takeTime 无时间戳 → -1");
        check(l == QStringLiteral("这一行没有时间"), "takeTime 无时间戳不改动原文", l);
    }

    // ---------- 2. buildSourceLines：材料整理 ----------
    QVector<QPair<qint64, QString>> clips;
    clips << qMakePair<qint64, QString>(300000, QStringLiteral("第一题"));
    clips << qMakePair<qint64, QString>(400000, QString()); // 空标签应被丢弃

    const QString summary = QStringLiteral(
        "# 内容总结\n"
        "[00:01:00] 1) 本节课讲了多模态融合\n"
        "\n"
        "**2) 注意力机制**\n"
        "（这行是括号注释）\n");
    const QVector<KnowledgeCard> noCards;
    const QVector<SourceLine> lines = buildSourceLines(summary, noCards, clips);
    check(lines.size() == 4, "buildSourceLines 行数（标题+2要点+1断点）",
          QString::number(lines.size()));
    check(!lines.isEmpty() && lines.at(0).ms == 60000, "buildSourceLines 首行时间");
    check(!lines.isEmpty() && lines.at(0).text == QStringLiteral("本节课讲了多模态融合"),
          "buildSourceLines 去时间/去序号后剩正文",
          lines.isEmpty() ? QString() : lines.at(0).text);
    check(lines.size() > 1 && lines.at(1).text == QStringLiteral("注意力机制"),
          "buildSourceLines 去加粗与正文序号", lines.size() > 1 ? lines.at(1).text : QString());
    check(lines.size() > 3 && lines.at(3).fromClip, "buildSourceLines 末行为断点材料");
    check(lines.size() > 3 && lines.at(3).text.contains(QStringLiteral("【断点】第一题")),
          "buildSourceLines 断点带前缀");

    // 卡片材料：概括 + 详解各一行，时间取卡片起点；纯小节标题行与分隔线被剔除
    {
        KnowledgeCard c;
        c.type = KnowledgeCard::Segment;
        c.subType = QStringLiteral("concept");
        c.title = QStringLiteral("多模态融合");
        c.summary = QStringLiteral("把文本图像语音融合起来理解");
        c.detail = QStringLiteral("定义：联合建模；例：图文检索。");
        c.startMs = 60000;
        KnowledgeCard qa; // 非分段卡不进材料
        qa.type = KnowledgeCard::Qa;
        qa.title = QStringLiteral("答疑卡");
        qa.startMs = 120000;
        const QVector<SourceLine> l3 =
            buildSourceLines(QStringLiteral("【重点与易错点】\n"
                                            "———— 详细笔记 ————\n"
                                            "[00:02:00] 普通要点行"),
                             QVector<KnowledgeCard> { c, qa }, {});
        check(l3.size() == 3, "卡片材料行数（要点行+概括+详解；纯标题行/分隔线剔除）",
              QString::number(l3.size()));
        check(l3.size() > 1 && l3.at(1).text.contains(QStringLiteral("【卡片·概念】多模态融合")),
              "卡片行带类型徽标与标题", l3.size() > 1 ? l3.at(1).text : QString());
        check(l3.size() > 2 && l3.at(2).text.contains(QStringLiteral("详解"))
                  && l3.at(2).text.contains(QStringLiteral("联合建模")),
              "详解行带定义性表述", l3.size() > 2 ? l3.at(2).text : QString());
        check(l3.size() > 1 && l3.at(1).ms == 60000, "卡片行时间取卡片起点");
    }

    // 正文序号必须剥掉（与清单行号撞车会让模型取错行号），但数字内容不能误伤
    {
        QVector<QPair<qint64, QString>> none;
        const QVector<SourceLine> l2 = buildSourceLines(
            QStringLiteral("[00:00:05] 1) 带右括号序号\n"
                           "[00:00:06] 2、带顿号序号\n"
                           "[00:00:07] 3. 带点号序号\n"
                           "[00:00:08] 一、带中文序号\n"
                           "[00:00:09] 圆周率约等于 3.14 这个数\n"
                           "[00:00:10] 4.14 不是序号\n"),
            noCards, none);
        check(l2.size() == 6, "listMarker 六行都在", QString::number(l2.size()));
        check(l2.size() > 0 && l2.at(0).text == QStringLiteral("带右括号序号"), "剥 1)",
              l2.isEmpty() ? QString() : l2.at(0).text);
        check(l2.size() > 1 && l2.at(1).text == QStringLiteral("带顿号序号"), "剥 2、",
              l2.size() > 1 ? l2.at(1).text : QString());
        check(l2.size() > 2 && l2.at(2).text == QStringLiteral("带点号序号"), "剥 3. ",
              l2.size() > 2 ? l2.at(2).text : QString());
        check(l2.size() > 3 && l2.at(3).text == QStringLiteral("带中文序号"), "剥 一、",
              l2.size() > 3 ? l2.at(3).text : QString());
        check(l2.size() > 4 && l2.at(4).text == QStringLiteral("圆周率约等于 3.14 这个数"),
              "不误伤句中的 3.14", l2.size() > 4 ? l2.at(4).text : QString());
        check(l2.size() > 5 && l2.at(5).text == QStringLiteral("4.14 不是序号"),
              "不误伤行首无空白的 4.14", l2.size() > 5 ? l2.at(5).text : QString());
    }

    // ---------- 3. parsePoints：行号回解 ----------
    QVector<Subtitle::Cue> cues;
    cues << Subtitle::Cue{60000, 63000, QStringLiteral("多模态是融合文本图像语音"), {}};
    cues << Subtitle::Cue{300000, 303000, QStringLiteral("这道题考的是栈和队列"), {}};

    const QString modelOut = QStringLiteral(
        "```\n"
        "1. 多模态 | 跨模态, multimodal\n"
        "2. 注意力机制\n"
        "4. 栈 | stack、堆栈\n"
        "3. 无\n"
        "9. 越界的行号\n"
        "2. 注意力机制\n"
        "上面这些就是本节的知识点。\n"
        "```\n");
    const QVector<KnowledgePoint> pts = parsePoints(modelOut, lines, cues, QStringLiteral("/v.mp4"));

    check(pts.size() == 3, "parsePoints 录用条数（围栏/无/越界/重复/解释行均剔除）",
          QString::number(pts.size()));
    check(!pts.isEmpty() && pts.at(0).term == QStringLiteral("多模态"), "parsePoints 首条名称");
    check(!pts.isEmpty() && aliasesOf(pts.at(0)) == QStringLiteral("跨模态/multimodal"),
          "parsePoints 别名拆分", pts.isEmpty() ? QString() : aliasesOf(pts.at(0)));
    check(!pts.isEmpty() && pts.at(0).startMs == 60000, "parsePoints 行号→出处时间");
    check(!pts.isEmpty() && pts.at(0).snippet.contains(QStringLiteral("多模态是融合")),
          "parsePoints 出处片段取自字幕原文", pts.isEmpty() ? QString() : pts.at(0).snippet);
    check(pts.size() > 1 && pts.at(1).term == QStringLiteral("注意力机制"),
          "parsePoints 无竖线行也能解析");
    check(pts.size() > 1 && pts.at(1).aliases.isEmpty(), "parsePoints 无别名时为空");
    check(pts.size() > 2 && aliasesOf(pts.at(2)) == QStringLiteral("stack/堆栈"),
          "parsePoints 顿号分隔的别名");
    check(pts.size() > 2 && pts.at(2).source == QStringLiteral("clip"),
          "parsePoints 断点来源标记为 clip", pts.size() > 2 ? pts.at(2).source : QString());
    check(pts.size() > 2 && pts.at(2).startMs == 300000, "parsePoints 断点行时间");

    // 时间离任何字幕都太远 → 不硬凑出处
    {
        QVector<SourceLine> far;
        far << SourceLine{900000, QStringLiteral("很久以后的一行"), false};
        const QVector<KnowledgePoint> p2 =
            parsePoints(QStringLiteral("1. 孤立知识点"), far, cues, QStringLiteral("/v.mp4"));
        check(p2.size() == 1 && p2.at(0).snippet.isEmpty(),
              "parsePoints 时间超出容差 → 出处留空",
              p2.isEmpty() ? QString() : p2.at(0).snippet);
        check(p2.size() == 1 && p2.at(0).startMs == 900000, "parsePoints 出处时间仍保留");
    }

    std::printf("\nPASS=%d  FAIL=%d\n", g_pass, g_fail);
    return g_fail > 0 ? 1 : 0;
}
