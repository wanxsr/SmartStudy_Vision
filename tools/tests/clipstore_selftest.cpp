// 断点存储自测（非产品代码）：验证"重新生成替换旧结果"与"手动断点永不被动"两条语义。
// 缓存用独立 org/app 隔离，不污染真实 history.db。
// 用法见 tools/clipstore_selftest.sh
#include "clipstore.h"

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

static Clip mk(qint64 start, Clip::Type type, const QString &label)
{
    Clip c;
    c.start = start;
    c.end = start + 3000;
    c.type = type;
    c.label = label;
    return c;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("SSVClipStoreSelfTest"));
    QCoreApplication::setApplicationName(QStringLiteral("Test"));

    ClipStore &store = ClipStore::instance();
    const QString path = QStringLiteral("D:/fake/demo.mp4");

    // ---- 重新生成替换旧结果（不再越跑越多）----
    {
        store.clearClips(path);
        store.replaceGenerated(path, {mk(10000, Clip::Scene, "段落断点"),
                                      mk(200000, Clip::Scene, "段落断点")},
                               Clip::Scene);
        check("首次生成写入 2 个", store.clips(path).size() == 2,
              QStringLiteral("实际 %1").arg(store.clips(path).size()));

        store.replaceGenerated(path, {mk(50000, Clip::Scene, "段落断点"),
                                      mk(150000, Clip::Scene, "段落断点"),
                                      mk(400000, Clip::Scene, "段落断点")},
                               Clip::Scene);
        check("重跑后替换为 3 个（旧的 10s/200s 不残留）", store.clips(path).size() == 3,
              QStringLiteral("实际 %1").arg(store.clips(path).size()));
        bool stale = false;
        for (const Clip &c : store.clips(path))
            if (c.start == 10000 || c.start == 200000)
                stale = true;
        check("旧结果确实被清掉", !stale);
    }

    // ---- 只替换同类型，其他来源的断点保留 ----
    {
        store.clearClips(path);
        store.replaceGenerated(path, {mk(10000, Clip::Scene, "段落断点")}, Clip::Scene);
        store.replaceGenerated(path, {mk(30000, Clip::Keyword, "栈")}, Clip::Keyword);
        store.replaceGenerated(path, {mk(60000, Clip::Ai, "第一题")}, Clip::Ai);
        check("三种来源共存共 3 个", store.clips(path).size() == 3,
              QStringLiteral("实际 %1").arg(store.clips(path).size()));
        store.replaceGenerated(path, {mk(90000, Clip::Ai, "第二题")}, Clip::Ai);
        const QVector<Clip> after = store.clips(path);
        check("替换 AI 后仍是 3 个（只换 AI 那一个）", after.size() == 3,
              QStringLiteral("实际 %1").arg(after.size()));
        bool aiOk = false, sceneKept = false;
        for (const Clip &c : after) {
            if (c.type == Clip::Ai && c.start == 90000 && c.label == QStringLiteral("第二题"))
                aiOk = true;
            if (c.type == Clip::Scene && c.start == 10000)
                sceneKept = true;
        }
        check("AI 断点被换成新的", aiOk);
        check("段落断点不受影响", sceneKept);
    }

    // ---- 生成结果为空时，清掉该类型的旧结果（本次没检测到就该是空的）----
    {
        store.clearClips(path);
        store.replaceGenerated(path, {mk(10000, Clip::Scene, "段落断点")}, Clip::Scene);
        store.replaceGenerated(path, {}, Clip::Scene);
        check("本次没检测到 → 该类型旧断点被清空", store.clips(path).isEmpty(),
              QStringLiteral("实际 %1").arg(store.clips(path).size()));
    }

    // ---- 手动断点永不被生成结果挤掉（此前 1.5s 合并会悄悄吃掉）----
    {
        store.clearClips(path);
        store.addClip(path, mk(100000, Clip::Manual, "手动断点"));
        // 生成一个落在手动断点之后 0.5s 的断点（旧规则会把手动断点吃掉）
        store.replaceGenerated(path, {mk(100500, Clip::Ai, "第一题")}, Clip::Ai);
        const QVector<Clip> after = store.clips(path);
        bool manualKept = false;
        for (const Clip &c : after)
            if (c.type == Clip::Manual && c.start == 100000)
                manualKept = true;
        check("紧邻生成断点的手动断点仍在", manualKept,
              QStringLiteral("实际 %1 个断点").arg(after.size()));
        // 生成断点落在手动断点 0.5s 后 → 属重复，被丢弃；留下的是手动那个
        check("重复的生成断点被丢弃，留下的仍是手动断点",
              after.size() == 1 && after.constFirst().type == Clip::Manual,
              QStringLiteral("实际 %1 个，首个类型 %2")
                  .arg(after.size())
                  .arg(after.isEmpty() ? -1 : static_cast<int>(after.constFirst().type)));
    }

    // ---- 生成断点彼此过近仍去重（1.5s 规则对手动以外的照旧生效）----
    {
        store.clearClips(path);
        store.replaceGenerated(path, {mk(10000, Clip::Scene, "段落断点"),
                                      mk(10500, Clip::Scene, "段落断点")},
                               Clip::Scene);
        check("生成断点彼此 0.5s → 去重保留 1 个", store.clips(path).size() == 1,
              QStringLiteral("实际 %1").arg(store.clips(path).size()));
    }

    store.clearClips(path);

    if (g_fail == 0)
        std::printf("\n全部用例通过\n");
    else
        std::printf("\n%d 个用例失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
