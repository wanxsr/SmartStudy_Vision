// 知识卡片库自测（非产品代码）：分段卡整批替换、答疑卡追加/删除、导出清单、
// OCR 缓存新鲜度（视频内容变了旧识别作废）。用独立 org/app 隔离，不碰真实 history.db。
// 用法见 tools/cardstore_selftest.sh
#include "cardstore.h"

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

static KnowledgeCard mkSegment(const QString &title, qint64 startMs,
                               const QString &subType = QStringLiteral("summary"))
{
    KnowledgeCard c;
    c.type = KnowledgeCard::Segment;
    c.subType = subType;
    c.title = title;
    c.summary = title + QStringLiteral("的摘要");
    c.startMs = startMs;
    c.endMs = startMs + 120000;
    c.keywords = {QStringLiteral("关键词")};
    return c;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("SSVCardStoreSelfTest"));
    QCoreApplication::setApplicationName(QStringLiteral("Test"));

    CardStore &store = CardStore::instance();
    const QString path = QStringLiteral("D:/fake/demo.mp4");

    // ---- 分段卡整批替换 ----
    {
        store.removeFor(path);
        QVector<KnowledgeCard> first{mkSegment(QStringLiteral("本课目标"), 0),
                                     mkSegment(QStringLiteral("名词解释"), 180000)};
        first.first().detail = QStringLiteral("定义：…；原理：…；例：…。");
        check("首次写入 2 张分段卡", store.replaceSegmentCards(path, first) == 2);
        check("cardsFor 可读回 2 张", store.cardsFor(path).size() == 2);
        check("detail 列读回一致",
              store.cardsFor(path).first().detail.contains(QStringLiteral("原理")));

        QVector<KnowledgeCard> second{mkSegment(QStringLiteral("动词时态"), 60000),
                                      mkSegment(QStringLiteral("代码演示"), 240000),
                                      mkSegment(QStringLiteral("补码"), 360000)};
        store.replaceSegmentCards(path, second);
        const auto cards = store.cardsFor(path);
        check("重跑后替换为 3 张（旧卡不残留）", cards.size() == 3,
              QStringLiteral("实际 %1").arg(cards.size()));
        bool stale = false;
        for (const auto &c : cards)
            if (c.title == QStringLiteral("本课目标") || c.title == QStringLiteral("名词解释"))
                stale = true;
        check("旧分段卡确实被清掉", !stale);
    }

    // ---- 答疑卡追加不受分段卡替换影响 ----
    {
        KnowledgeCard qa;
        qa.path = path;
        qa.type = KnowledgeCard::Qa;
        qa.subType = QStringLiteral("question");
        qa.title = QStringLiteral("补码和反码的区别");
        qa.summary = QStringLiteral("回答内容");
        qa.startMs = 200000;
        const int id = store.addCard(&qa);
        check("答疑卡追加成功（回填 id）", id > 0);
        store.replaceSegmentCards(path, {mkSegment(QStringLiteral("新卡片"), 0)});
        const auto after = store.cardsFor(path);
        check("分段卡替换后答疑卡仍在", after.size() == 2);

        check("removeCard 删除答疑卡", store.removeCard(id));
        check("删除后剩 1 张", store.cardsFor(path).size() == 1);
    }

    // ---- 导出清单 ----
    {
        store.removeFor(path);
        store.replaceSegmentCards(path, {mkSegment(QStringLiteral("卡片A"), 0)});
        const int idA = store.cardsFor(path).first().id;
        check("setManifest 写入清单", store.setManifest(idA, QStringLiteral("知映/课程/00-00-00_卡片A.md"),
                                                        QStringLiteral("hash-1")));
        check("manifestFor 读回清单", store.manifestFor(path).size() == 1
                                          && store.manifestFor(path).first().cardId == idA);
        store.replaceSegmentCards(path, {mkSegment(QStringLiteral("卡片B"), 0)});
        check("分段卡替换后旧清单行随之清理", store.manifestFor(path).isEmpty());
        const int idB = store.cardsFor(path).first().id;
        store.setManifest(idB, QStringLiteral("x.md"), QStringLiteral("h"));
        store.removeFor(path);
        check("removeFor 连清单一起清", store.manifestFor(path).isEmpty());
    }

    // ---- OCR 缓存新鲜度 ----
    {
        store.removeFor(path);
        store.setOcr(path, 120000, 1000, 2000, QStringLiteral("PPT 标题：绪论"));
        QString out;
        check("同内容命中缓存", store.ocrFor(path, 120000, 1000, 2000, &out)
                                    && out.contains(QStringLiteral("绪论")));
        check("视频大小变化 → 缓存失效", !store.ocrFor(path, 120000, 9999, 2000, &out));
        check("视频 mtime 变化 → 缓存失效", !store.ocrFor(path, 120000, 1000, 9999, &out));
    }

    std::printf("\n%d 项失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
