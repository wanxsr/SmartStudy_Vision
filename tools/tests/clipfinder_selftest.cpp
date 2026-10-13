// ===== AiClipFinder 集成自测（真实类，真实 API）=====
// 直接链接 src/llm/clipfinder.cpp + llmutils.cpp，跑真实的：
//  ① 多段循环（长字幕按字数预算切段、逐段请求、跨段合并去重、抽稀到目标数）
//  ② 断点命名（labelAsync：本地检测位置 → 云端短标签）
//  ③ stop() 中止后不再发信号（代次守卫）
// 用法见 tools/clipfinder_selftest.sh
#include "clipfinder.h"
#include "settingsdialog.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTimer>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool cond, const QString &detail = QString())
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                detail.isEmpty() ? "" : "  ", detail.toUtf8().constData());
    if (!cond)
        ++g_fail;
}

// 仿真的课堂字幕：约 200 句、70 分钟，足够逼出多段路径
static QVector<Subtitle::Cue> longCues()
{
    const QStringList base = {
        QStringLiteral("同学们好，这节课我们来讲数据结构里的线性表"),
        QStringLiteral("先看第一题，顺序表和链表的区别是什么"),
        QStringLiteral("顺序表用一段连续的存储单元依次存放数据元素"),
        QStringLiteral("它的优点是支持随机访问，按下标就能直接定位"),
        QStringLiteral("缺点是插入和删除需要移动大量元素"),
        QStringLiteral("链表则是用一组任意的存储单元来存放数据元素"),
        QStringLiteral("每个结点除了数据域还要存一个指针域指向后继"),
        QStringLiteral("链表插入删除只需要改指针，不需要移动元素"),
        QStringLiteral("接下来看第二题，栈和队列有什么不同"),
        QStringLiteral("栈是后进先出，只允许在栈顶进行插入和删除"),
        QStringLiteral("队列是先进先出，入队在队尾，出队在队头"),
        QStringLiteral("第三题我们看二叉树，先讲二叉树的性质"),
        QStringLiteral("二叉树每个结点最多有两个孩子，左右子树有顺序"),
        QStringLiteral("最后讲二叉树的遍历，分前序中序和后序"),
        QStringLiteral("已知前序和中序可以唯一确定一棵二叉树"),
    };
    QVector<Subtitle::Cue> cues;
    qint64 t = 5000;
    for (int round = 0; round < 14; ++round) {
        for (const QString &s : base) {
            cues << Subtitle::Cue{t, t + 3500,
                                  QStringLiteral("%1（第 %2 轮）").arg(s).arg(round + 1), {}};
            t += 20000;
        }
    }
    return cues;
}

static QVector<Subtitle::Cue> shortCues()
{
    QVector<Subtitle::Cue> all = longCues();
    return all.mid(0, 24); // 约 8 分钟，单段
}

int main(int argc, char *argv[])
{
    // 无缓冲：崩溃时也能看到已跑到哪一步（块缓冲会把输出全丢掉）
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    QCoreApplication app(argc, argv);
    // 用真实 App 的 org/app，才能读到设置里那份 Key（只读，不写）
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));

    AiClipFinder finder;
    if (!finder.available()) {
        std::printf("[跳过] 未配置在线 API Key。\n");
        return 0;
    }
    std::printf("== 已配 Key，开始联网用例 ==\n");

    // ---------- ① 单段自动断点 ----------
    {
        const QVector<Subtitle::Cue> cues = shortCues();
        QVector<QPair<qint64, QString>> got;
        QString err;
        bool done = false;
        QObject::connect(&finder, &AiClipFinder::finished, &app,
                         [&](const QString &, const QVector<QPair<qint64, QString>> &b) {
                             got = b;
                             done = true;
                             app.quit();
                         });
        QObject::connect(&finder, &AiClipFinder::failed, &app,
                         [&](const QString &, const QString &r) {
                             err = r;
                             done = true;
                             app.quit();
                         });
        QElapsedTimer t;
        t.start();
        finder.findAsync(QStringLiteral("/fake/a.mp4"), cues, QString(), cues.constLast().end);
        QTimer::singleShot(120000, &app, &QCoreApplication::quit);
        app.exec();
        std::printf("  （耗时 %lldms）\n", static_cast<long long>(t.elapsed()));
        check("单段：收到结果", done && err.isEmpty(), err);
        // 目标数是上限不是配额（提示词要求"宁少勿滥"），模型少标几个是正常的
        check("单段：断点数不超过目标上限 24 且非空", got.size() >= 2 && got.size() <= 24,
              QStringLiteral("实际 %1 个").arg(got.size()));
        check("单段：断点落在字幕时间轴上", [&] {
            const qint64 total = cues.constLast().end;
            for (const auto &b : got)
                if (b.first < 0 || b.first > total)
                    return false;
            return true;
        }());
        check("单段：断点按时间升序", [&] {
            for (int i = 1; i < got.size(); ++i)
                if (got.at(i).first < got.at(i - 1).first)
                    return false;
            return true;
        }());
        check("单段：标签非空且不含「标签：」前缀", [&] {
            for (const auto &b : got)
                if (b.second.isEmpty() || b.second.startsWith(QStringLiteral("标签")))
                    return false;
            return true;
        }());
        for (const auto &b : got)
            std::printf("      %6lldms  %s\n", static_cast<long long>(b.first),
                        b.second.toUtf8().constData());
        // 关键：本块的信号处理器按引用捕获了块内局部变量，块结束即悬空——
        // 不解除连接，下一块的首个信号就会写已销毁的栈变量（实测段错误）
        finder.disconnect();
    }

    // ---------- ② 多段（长字幕）：覆盖全片 ----------
    {
        const QVector<Subtitle::Cue> cues = longCues();
        QVector<QPair<qint64, QString>> got;
        QString err;
        QStringList progress;
        bool done = false;
        QObject::connect(&finder, &AiClipFinder::stateChanged, &app,
                         [&](const QString &s) { progress << s; });
        QObject::connect(&finder, &AiClipFinder::finished, &app,
                         [&](const QString &, const QVector<QPair<qint64, QString>> &b) {
                             got = b;
                             done = true;
                             app.quit();
                         });
        QObject::connect(&finder, &AiClipFinder::failed, &app,
                         [&](const QString &, const QString &r) {
                             err = r;
                             done = true;
                             app.quit();
                         });
        QElapsedTimer t;
        t.start();
        finder.findAsync(QStringLiteral("/fake/long.mp4"), cues,
                         QStringLiteral("栈 队列"), cues.constLast().end);
        QTimer::singleShot(300000, &app, &QCoreApplication::quit);
        app.exec();
        std::printf("  （耗时 %lldms，%lld 句字幕）\n", static_cast<long long>(t.elapsed()),
                    static_cast<long long>(cues.size()));
        check("多段：收到结果", done && err.isEmpty(), err);
        check("多段：上报了分段进度", progress.size() >= 2,
              QStringLiteral("进度信号 %1 次").arg(progress.size()));
        const qint64 total = cues.constLast().end;
        int firstHalf = 0, secondHalf = 0;
        for (const auto &b : got)
            (b.first < total / 2 ? firstHalf : secondHalf)++;
        check("多段：断点覆盖全片（后半段也有）", secondHalf > 0,
              QStringLiteral("前半 %1 / 后半 %2").arg(firstHalf).arg(secondHalf));
        check("多段：断点数不超过目标上限 24", got.size() <= 24,
              QStringLiteral("实际 %1 个").arg(got.size()));
        // 跨段去重：相邻断点间隔 >= 18s
        bool spacingOk = true;
        for (int i = 1; i < got.size(); ++i)
            if (got.at(i).first - got.at(i - 1).first < 18000)
                spacingOk = false;
        check("多段：跨段近邻已去重（间隔 >= 18s）", spacingOk);
        for (const auto &b : got)
            std::printf("      %6lldms  %s\n", static_cast<long long>(b.first),
                        b.second.toUtf8().constData());
        finder.disconnect();
    }

    // ---------- ③ 断点命名（本地检测结果 → 云端短标签）----------
    {
        const QVector<Subtitle::Cue> cues = shortCues();
        QVector<qint64> positions;
        for (int i : {2, 8, 11, 14}) // 模拟本地段落检测切出的位置
            positions << cues.at(i).start;
        QVector<QPair<qint64, QString>> got;
        QString err;
        bool done = false;
        QObject::connect(&finder, &AiClipFinder::finished, &app,
                         [&](const QString &, const QVector<QPair<qint64, QString>> &b) {
                             got = b;
                             done = true;
                             app.quit();
                         });
        QObject::connect(&finder, &AiClipFinder::failed, &app,
                         [&](const QString &, const QString &r) {
                             err = r;
                             done = true;
                             app.quit();
                         });
        finder.labelAsync(QStringLiteral("/fake/a.mp4"), cues, positions);
        QTimer::singleShot(120000, &app, &QCoreApplication::quit);
        app.exec();
        check("命名：收到标签", done && err.isEmpty(), err);
        check("命名：条数与待命名位置一致", got.size() == positions.size(),
              QStringLiteral("待命名 %1 / 返回 %2").arg(positions.size()).arg(got.size()));
        // 位置必须与输入完全对齐（否则标签会贴到错误的时间点）
        bool posOk = true;
        for (int i = 0; i < qMin(got.size(), positions.size()); ++i)
            if (got.at(i).first != positions.at(i))
                posOk = false;
        check("命名：标签时间与输入位置严格对齐", posOk);
        for (const auto &b : got)
            std::printf("      %6lldms  %s\n", static_cast<long long>(b.first),
                        b.second.toUtf8().constData());
        finder.disconnect();
    }

    // ---------- ④ stop() 后不再发信号（代次守卫）----------
    {
        const QVector<Subtitle::Cue> cues = longCues();
        int signalsAfterStop = 0;
        QObject::connect(&finder, &AiClipFinder::finished, &app,
                         [&](const QString &, const QVector<QPair<qint64, QString>> &) {
                             ++signalsAfterStop;
                         });
        QObject::connect(&finder, &AiClipFinder::failed, &app,
                         [&](const QString &, const QString &) { ++signalsAfterStop; });
        finder.findAsync(QStringLiteral("/fake/long.mp4"), cues, QString(), cues.constLast().end);
        QTimer::singleShot(300, &app, [&]() { finder.stop(); });
        QTimer::singleShot(8000, &app, &QCoreApplication::quit); // 等足够久，让在途请求回来
        app.exec();
        check("取消：stop() 后不再上报结果", signalsAfterStop == 0,
              QStringLiteral("stop 后收到 %1 个信号").arg(signalsAfterStop));
        // stop() 后 m_busy 必须复位：立刻再发起一次，若还占用会同步报「已有断点识别在进行」
        QString busyErr;
        bool busyResponded = false;
        QObject::connect(&finder, &AiClipFinder::failed, &app,
                         [&](const QString &, const QString &r) {
                             busyErr = r;
                             busyResponded = true;
                             app.quit();
                         });
        QObject::connect(&finder, &AiClipFinder::finished, &app,
                         [&](const QString &, const QVector<QPair<qint64, QString>> &) {
                             busyResponded = true;
                             app.quit();
                         });
        QTimer::singleShot(50, &app, [&]() {
            finder.findAsync(QStringLiteral("/fake/reuse.mp4"), cues, QString(),
                             cues.constLast().end);
            QTimer::singleShot(150, &app, [&]() { finder.stop(); }); // 只验证能否发起，不跑完
            QTimer::singleShot(5000, &app, &QCoreApplication::quit);
        });
        app.exec();
        check("取消：stop() 后可立刻再次发起（状态复位）",
              !busyResponded || busyErr != QStringLiteral("已有断点识别在进行"), busyErr);
    }

    if (g_fail == 0)
        std::printf("\n全部用例通过\n");
    else
        std::printf("\n%d 个用例失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
