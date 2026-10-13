// 卡片解析自测（离线，不发网络请求）：驱动 CardParse::parseCardsResponse 解析
// 各种形态的模型输出（纯 JSON / 代码围栏 / 坏编号 / 类型越界 / 对象包裹 / 乱码）。
// AppSettings 用桩（不编 settingsdialog.cpp），Key 给假值即可走纯解析路径。
// 用法见 tools/cards_selftest.sh
#include "cardgenerator.h"

#include <QCoreApplication>
#include <QString>
#include <QVector>

#include <cstdio>

// ---- AppSettings 桩（只桩 cardgenerator/llmutils 引用到的符号）----
namespace AppSettings {
QString llmApiKey() { return QStringLiteral("test-key"); }
QString llmApiBase() { return QString(); }
QString llmApiModel() { return QString(); }
QString llamaCliPath() { return QString(); }
} // namespace AppSettings

static int g_fail = 0;

static void check(const char *name, bool cond, const QString &detail = QString())
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                detail.isEmpty() ? "" : "  ", detail.toUtf8().constData());
    if (!cond)
        ++g_fail;
}

static QVector<SegmentFusion::ContentSegment> mkSegments(int n)
{
    QVector<SegmentFusion::ContentSegment> out;
    for (int i = 0; i < n; ++i) {
        SegmentFusion::ContentSegment s;
        s.startMs = i * 120000;
        s.endMs = s.startMs + 120000;
        out << s;
    }
    return out;
}

static Subtitle::Cue mkCue(qint64 startMs)
{
    Subtitle::Cue c;
    c.start = startMs;
    c.end = startMs + 2000;
    c.text = QStringLiteral("内容");
    return c;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    const auto segs = mkSegments(3);
    for (const SegmentFusion::ContentSegment &s : segs)
        const_cast<SegmentFusion::ContentSegment &>(s).cues << mkCue(s.startMs);

    // T1 标准 JSON 数组：idx 映射回段起止时间
    {
        const QString out = QStringLiteral(
            "[{\"idx\":1,\"title\":\"本课目标\",\"summary\":\"介绍课程目标\","
            "\"keywords\":[\"目标\",\"课程\"],\"type\":\"summary\"},"
            "{\"idx\":2,\"title\":\"名词解释\",\"summary\":\"解释名词\","
            "\"keywords\":[\"名词\"],\"type\":\"concept\"}]");
        const auto cards = CardParse::parseCardsResponse(out, segs);
        check("T1 解析出 2 张卡", cards.size() == 2, QStringLiteral("size=%1").arg(cards.size()));
        if (cards.size() == 2) {
            check("T1 idx 映射段起止", cards.at(0).startMs == 0 && cards.at(1).startMs == 120000);
            check("T1 subType 透传", cards.at(1).subType == QStringLiteral("concept"));
            check("T1 类型为分段卡", cards.at(0).type == KnowledgeCard::Segment);
        }
    }

    // T2 markdown 代码围栏包裹
    {
        const QString out = QStringLiteral(
            "```json\n[{\"idx\":1,\"title\":\"标题\",\"summary\":\"摘要\","
            "\"keywords\":[],\"type\":\"summary\"}]\n```");
        const auto cards = CardParse::parseCardsResponse(out, segs);
        check("T2 围栏剥离后可解析", cards.size() == 1);
    }

    // T3 坏编号（0 / 越界 / 重复）丢弃，好条目保留
    {
        const QString out = QStringLiteral(
            "[{\"idx\":0,\"title\":\"坏\",\"summary\":\"x\",\"keywords\":[],\"type\":\"summary\"},"
            "{\"idx\":99,\"title\":\"越界\",\"summary\":\"x\",\"keywords\":[],\"type\":\"summary\"},"
            "{\"idx\":2,\"title\":\"第一条\",\"summary\":\"x\",\"keywords\":[],\"type\":\"summary\"},"
            "{\"idx\":2,\"title\":\"重复\",\"summary\":\"y\",\"keywords\":[],\"type\":\"summary\"}]");
        const auto cards = CardParse::parseCardsResponse(out, segs);
        check("T3 只留一条合法条目", cards.size() == 1
                                         && cards.first().title == QStringLiteral("第一条"),
              QStringLiteral("size=%1").arg(cards.size()));
    }

    // T4 未知类型归一为 summary；关键词去重限量
    {
        const QString out = QStringLiteral(
            "[{\"idx\":1,\"title\":\"标题\",\"summary\":\"摘要\",\"type\":\"weird\","
            "\"keywords\":[\"a\",\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\"]}]");
        const auto cards = CardParse::parseCardsResponse(out, segs);
        check("T4 未知类型归为 summary", cards.size() == 1
                                             && cards.first().subType == QStringLiteral("summary"));
        check("T4 关键词去重且 ≤6", cards.first().keywords.size() == 6,
              QStringLiteral("实际 %1").arg(cards.first().keywords.size()));
    }

    // T5 对象包裹 {"cards":[...]}
    {
        const QString out = QStringLiteral(
            "{\"cards\":[{\"idx\":3,\"title\":\"例题\",\"summary\":\"解法\","
            "\"keywords\":[],\"type\":\"example\"}]}");
        const auto cards = CardParse::parseCardsResponse(out, segs);
        check("T5 对象包裹可解析", cards.size() == 1
                                       && cards.first().subType == QStringLiteral("example"));
    }

    // T6 完全乱码 → 空列表（由调用方判定整包失败）
    {
        check("T6 乱码返回空", CardParse::parseCardsResponse(QStringLiteral("抱歉我做不到"), segs).isEmpty());
    }

    // T7 标题摘要全空的条目被丢弃
    {
        const QString out = QStringLiteral(
            "[{\"idx\":1,\"title\":\"\",\"summary\":\"\",\"keywords\":[],\"type\":\"summary\"},"
            "{\"idx\":1,\"title\":\"好卡\",\"summary\":\"x\",\"keywords\":[],\"type\":\"summary\"}]");
        const auto cards = CardParse::parseCardsResponse(out, segs);
        check("T7 空卡丢弃", cards.size() == 1 && cards.first().title == QStringLiteral("好卡"));
    }

    // T8 detail（详细讲解）字段透传；缺失时留空不报错
    {
        const QString out = QStringLiteral(
            "[{\"idx\":1,\"title\":\"概念卡\",\"summary\":\"一句概括\","
            "\"detail\":\"定义：…；原理：…；例子：…。\",\"keywords\":[],\"type\":\"concept\"},"
            "{\"idx\":2,\"title\":\"无详解\",\"summary\":\"另一句\","
            "\"keywords\":[],\"type\":\"summary\"}]");
        const auto cards = CardParse::parseCardsResponse(out, segs);
        check("T8 解析出 2 张卡", cards.size() == 2, QStringLiteral("size=%1").arg(cards.size()));
        if (cards.size() == 2) {
            check("T8 detail 透传",
                  cards.at(0).detail.contains(QStringLiteral("原理")));
            check("T8 缺 detail 留空", cards.at(1).detail.isEmpty());
        }
    }

    std::printf("\n%d 项失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
