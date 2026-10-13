// ===== 提炼管线端到端探针：链接 Debug 构建目录里的真实 qaagent.cpp.obj，
//        用真实视频字幕成稿（history.db）+ 真实在线 Key 跑完整提炼链路——
//        分块通览 → 采样画面 → glm-4v-flash 视觉识别 → 按时间合并 → finished。
//        验证 2026-10-11 提炼改造（分块+视觉扫帧）的端到端行为，GUI 之外全真。
// 模式（argv[2]，缺省 extract）：
//   extract —— 单段全链（真实字幕成稿）
//   seq     —— 连续场景：首次提炼 → 立即再问（画面笔记缓存命中=流式快路径）
//              → 第三次提问 2.5s 后 stop()（验证多路中止干净、busy 复位、无迟到信号）
//   chunks  —— 合成 ~5 万字假字幕（400 条）逼出多段分块路径（真实分块/云端/合并；
//              库里尚无 1 小时以上成稿课程，多段路径只能这样实测）
//   ask     —— 普通答疑（"现在这里在讲什么"，positionMs=5min）：词面检索+位置上下文
//              → 流式作答，验证 10-10 重做的锚点优先展开与时间引用
//   battery —— 问答连测 6 类问题（指代/词面/跨段对比/无材料防编造/全片罗列/数字切词）
//              + busy 防重入 + 流式中 stop()，逐问落盘 q1..q6.txt 供人工审阅
//   aiclip  —— AI 自动标签（AiClipFinder 全片断点识别，真实云端）：分段/双层编号
//              纠偏/密度收敛/解析落点全链验证
// 编译（在仓库根目录，Git Bash；OBJ/MOC 目录按实际构建位置调整，见 AGENTS 2026-10-11）：
//   g++ -std=gnu++17 -O0 -fexec-charset=UTF-8 tools/qa_pipeline_probe.cpp <各 moc_qaagent 等 .cpp> \
//       -o build/qa_pipeline_probe.exe -Isrc <各模块 include> <依赖 obj 闭包> <Qt/OpenCV 库>
// 产物：%TEMP%/qa_pipeline/{answer.txt,states.log,summary.txt}
// 注意：会真实调用云端 API（免费额度）；视频路径须真实存在（扫帧要 ffmpeg 截图）。
#include "qaagent.h"
#include "clipfinder.h"
#include "llmutils.h"
#include "subtitlecache.h"
#include "subtitlestore.h"
#include "summarygenerator.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTimer>
#include <cstdio>

static FILE *g_states = nullptr;
static QElapsedTimer g_clock;
static int g_done = 0; // 0=跑着 1=finished 2=failed 3=timeout 4=stopped干净

static void logState(const char *tag, const QString &line)
{
    if (g_states)
        fprintf(g_states, "[%6.1fs] %s: %s\n", g_clock.elapsed() / 1000.0, tag,
                line.toUtf8().constData());
    fflush(g_states);
}

static void writeAnswer(const QString &dir, const QString &video, const QString &answer,
                        qint64 horizonMs)
{
    QFile f(dir + QStringLiteral("/answer.txt"));
    f.open(QIODevice::WriteOnly);
    f.write(answer.toUtf8());
    const QRegularExpression re(
        QStringLiteral("[\\[\\【](\\d{1,2}):(\\d{2})(?::(\\d{2}))?[\\]\\】]"));
    QRegularExpressionMatchIterator it = re.globalMatch(answer);
    qint64 prev = -1;
    int n = 0, nonMono = 0, outOfRange = 0;
    while (it.hasNext()) {
        const auto m = it.next();
        const qint64 p1 = m.captured(1).toLongLong();
        const qint64 p2 = m.captured(2).toLongLong();
        const bool hasH = !m.captured(3).isEmpty();
        const qint64 ms = hasH ? p1 * 3600000 + p2 * 60000 + m.captured(3).toLongLong() * 1000
                               : p1 * 60000 + p2 * 1000;
        if (ms < prev)
            ++nonMono;
        prev = ms;
        if (horizonMs > 0 && ms > horizonMs + 60000)
            ++outOfRange;
        ++n;
    }
    QFile s(dir + QStringLiteral("/summary.txt"));
    s.open(QIODevice::WriteOnly);
    s.write(QStringLiteral("items=%1\nnon_monotonic=%2\nout_of_range=%3\nelapsed_s=%4\n")
                .arg(n)
                .arg(nonMono)
                .arg(outOfRange)
                .arg(g_clock.elapsed() / 1000.0, 0, 'f', 1)
                .toUtf8());
}

static QaAgent *g_agent = nullptr;

static void runAsk(QCoreApplication &app, const QString &video, const QString &dir,
                   qint64 horizonMs)
{
    g_done = 0;
    g_agent->askAsync(video, QStringLiteral("帮我提炼一下这个视频中的各个题"), 0);
    // 轮询等待：finished/failed 由信号置 g_done；stop 场景由外部定时器判定
    auto *poll = new QTimer(&app);
    poll->setInterval(200);
    QObject::connect(poll, &QTimer::timeout, &app, [&app, poll, video, dir, horizonMs]() {
        if (g_done == 0)
            return;
        poll->stop();
        poll->deleteLater();
        if (g_done == 1) {
            // 成稿落盘（answer.txt/summary.txt）
            QFile a(dir + QStringLiteral("/answer.txt"));
            a.open(QIODevice::ReadOnly);
            writeAnswer(dir, video, QString::fromUtf8(a.readAll()), horizonMs);
        }
        app.quit();
    });
    poll->start();
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));

    const QString video = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                   : QStringLiteral("D:/MP4/猴博士.mp4");
    const QString mode = argc > 2 ? QString::fromLocal8Bit(argv[2]) : QStringLiteral("extract");
    if (!QFileInfo::exists(video)) {
        fprintf(stderr, "video not found\n");
        return 2;
    }

    QVector<Subtitle::Cue> cues;
    if (mode == QLatin1String("chunks")) {
        // 合成 400 条 ×~130 字 ≈ 5.2 万字（约 4.3 段 @12000 预算）逼出多段分块
        for (int i = 0; i < 400; ++i) {
            Subtitle::Cue c;
            c.start = i * 9000;
            c.end = c.start + 8500;
            c.text = QStringLiteral("第%1节 我们继续讲解这个章节的核心概念和它的典型应用场景，"
                                     "同学们要注意这一部分在考试里出现的频率非常高，"
                                     "接下来的例题会把这些抽象的定义落到具体的计算步骤上，"
                                     "大家先自己想一想再往下看，第%1节的要点就先讲到这里。")
                          .arg(i / 40 + 1);
            cues.append(c);
        }
    } else {
        QString model;
        if (!SubtitleCache::tryLoad(video, &cues, &model, nullptr, nullptr, nullptr)) {
            fprintf(stderr, "no subtitle cache for video\n");
            return 2;
        }
    }
    SubtitleStore::instance().setCues(video, cues);
    qint64 horizon = 0;
    for (const auto &c : cues)
        horizon = qMax(horizon, c.end);

    const QString dir = qEnvironmentVariable("TEMP") + QStringLiteral("/qa_pipeline");
    QDir().mkpath(dir);
    g_states = fopen(QString(dir + QStringLiteral("/states.log")).toLocal8Bit().constData(), "wb");

    QaAgent agent;
    g_agent = &agent;
    QObject::connect(&agent, &QaAgent::stateChanged, &app, [](const QString &s) {
        logState("STATE", s);
    });
    QObject::connect(&agent, &QaAgent::partial, &app, [](const QString &, const QString &soFar) {
        logState("PARTIAL", soFar.left(60));
    });
    QObject::connect(&agent, &QaAgent::finished, &app,
                     [&](const QString &, const QString &, const QString &answer) {
                         logState("FINISHED", QStringLiteral("len=%1").arg(answer.size()));
                         writeAnswer(dir, video, answer, horizon);
                         g_done = 1;
                     });
    QObject::connect(&agent, &QaAgent::failed, &app,
                     [&](const QString &, const QString &reason) {
                         logState("FAILED", reason);
                         g_done = 2;
                     });

    g_clock.start();
    logState("START", QStringLiteral("video=%1 cues=%2 mode=%3").arg(video).arg(cues.size()).arg(mode));

    if (mode == QLatin1String("seq")) {
        // 场景一：首次提炼（多路）
        runAsk(app, video, dir, horizon);
        app.exec();
        logState("PHASE1", QStringLiteral("done=%1 busy=%2").arg(g_done).arg(agent.busy()));
        if (g_done != 1)
            return 1;
        // 场景二：立即再问 → 画面笔记缓存命中 → 流式快路径（无“画面采样中”阶段）
        QFile::remove(dir + QStringLiteral("/states2.log"));
        // 换个 states 文件太绕：直接看时间线里是否再出现“画面采样中/画面 x/y”
        runAsk(app, video, dir, horizon);
        app.exec();
        logState("PHASE2", QStringLiteral("done=%1 busy=%2").arg(g_done).arg(agent.busy()));
        if (g_done != 1)
            return 1;
        // 场景三：提问后 2.5s stop() → 应干净中止：busy 复位、无 finished/failed 迟到
        g_agent->askAsync(video, QStringLiteral("帮我提炼一下这个视频中的各个题"), 0);
        QTimer::singleShot(2500, &app, [&]() {
            logState("STOP", QStringLiteral("busy=%1").arg(g_agent->busy()));
            g_agent->stop();
            const bool busyAfter = g_agent->busy();
            logState("STOPPED", QStringLiteral("busy_after=%1").arg(busyAfter));
            g_done = busyAfter ? 2 : 4;
        });
        QTimer::singleShot(8000, &app, [&]() {
            // stop 后 5.5s：若收到迟到 finished/failed，g_done 已被改成 1/2
            logState("LATE_CHECK", QStringLiteral("done=%1").arg(g_done));
            if (g_done == 4)
                app.quit();
        });
        app.exec();
        logState("RESULT", QStringLiteral("done=%1").arg(g_done));
        fprintf(stderr, "probe seq rc=%d (4=全部通过)\n", g_done);
        if (g_states)
            fclose(g_states);
        return g_done == 4 ? 0 : 1;
    }

    if (mode == QLatin1String("ask")) {
        // 普通答疑：位置上下文（指代问题）+ 词面检索 → 流式作答
        // （成稿落盘/体检由上方全局 finished/failed 处理器承担）
        agent.askAsync(video, QStringLiteral("现在这里在讲什么"), 300000); // 5 分钟处提问
        QTimer::singleShot(120000, &app, [&app]() { app.quit(); });
        app.exec();
        if (g_states)
            fclose(g_states);
        fprintf(stderr, "probe ask rc=%d\n", g_done);
        return g_done == 1 ? 0 : 1;
    }

    if (mode == QLatin1String("battery")) {
        // 问答连测：6 类问题逐问落盘 + busy 防重入 + 失败即停
        struct QCase
        {
            const char *file;
            const char *question;
            qint64 positionMs;
        };
        const QVector<QCase> cases = {
            { "q1.txt", "现在这里在讲什么", 300000 },              // 位置指代
            { "q2.txt", "圆环类物体的质心怎么求", 0 },             // 词面命中
            { "q3.txt", "规则物体和复合物体的质心有什么区别", 0 }, // 跨段对比
            { "q4.txt", "什么是区块链", 0 },                       // 无材料——不得编造
            { "q5.txt", "这门课一共讲了哪几类题", 0 },             // 全片罗列（普通答疑口径）
            { "q6.txt", "第3题的步骤是什么", 0 },                  // 数字切词
        };
        int idx = -1; // 当前在跑的问（-1=还没开始）
        g_done = 0;
        auto *poll = new QTimer(&app);
        poll->setInterval(300);
        auto *interject = new QTimer(&app);
        interject->setSingleShot(true);
        QObject::connect(&agent, &QaAgent::finished, &app,
                         [&](const QString &, const QString &, const QString &answer) {
                             QFile f(dir + QStringLiteral("/%1").arg(
                                             QString::fromUtf8(cases.at(idx).file)));
                             f.open(QIODevice::WriteOnly);
                             f.write(answer.toUtf8());
                             logState("FINISHED", cases.at(idx).file);
                             g_done = 1;
                         });
        QObject::connect(&agent, &QaAgent::failed, &app,
                         [&](const QString &, const QString &reason) {
                             if (reason.contains(QStringLiteral("已有提问"))) {
                                 logState("INTERJECT_REJECTED", reason); // 防重入符合预期
                                 return; // 不算失败：当前问继续
                             }
                             logState("FAILED", reason);
                             g_done = 2;
                         });
        // q4（无材料防编造）发出 12 秒后插问：必须落在流式中（busy=true）才有效；
        // 未 busy 则跳过（时序兜底，不打乱序列）
        QObject::connect(interject, &QTimer::timeout, &app, [&]() {
            if (idx != 3)
                return;
            if (!agent.busy()) {
                logState("INTERJECT_SKIPPED", QStringLiteral("not busy"));
                return;
            }
            agent.askAsync(video, QStringLiteral("插队问题"), 0);
        });
        QObject::connect(poll, &QTimer::timeout, &app, [&]() {
            if (g_done == 0)
                return; // 当前问题还在跑
            if (g_done == 2) {
                logState("BATTERY_FAIL", idx >= 0 ? cases.at(idx).file : "?");
                poll->stop();
                app.quit();
                return;
            }
            ++idx;
            if (idx >= cases.size()) {
                poll->stop();
                logState("BATTERY_DONE", QStringLiteral("%1 问全部完成").arg(idx));
                app.quit();
                return;
            }
            logState("ASK", QStringLiteral("q%1: %2")
                                .arg(idx + 1)
                                .arg(QString::fromUtf8(cases.at(idx).question)));
            g_done = 0; // 重置：只等当前这一问的 finished/failed
            agent.askAsync(video, QString::fromUtf8(cases.at(idx).question),
                           cases.at(idx).positionMs);
            if (idx == 3)
                interject->start(12000);
        });
        // 首问（poll 只负责"上一问完成→发下一问"，不负责第一问）
        idx = 0;
        logState("ASK", QStringLiteral("q1: %1").arg(cases.at(0).question));
        agent.askAsync(video, QString::fromUtf8(cases.at(0).question),
                       cases.at(0).positionMs);
        poll->start();
        QTimer::singleShot(420000, &app, [&app]() { app.quit(); });
        app.exec();
        if (g_states)
            fclose(g_states);
        fprintf(stderr, "probe battery rc=%d (%d/6)\n", g_done, idx + 1);
        return idx >= cases.size() ? 0 : 1;
    }

    if (mode == QLatin1String("summary")) {
        // 总结全链（map-reduce 分块批次 + 429 重试状态机）：真实云端
        SummaryGenerator gen2;
        QObject::connect(&gen2, &SummaryGenerator::stateChanged, &app, [](const QString &s) {
            logState("STATE", s);
        });
        QObject::connect(&gen2, &SummaryGenerator::finished, &app,
                         [&](const QString &, const QString &text) {
                             logState("FINISHED", QStringLiteral("len=%1").arg(text.size()));
                             QFile f(dir + QStringLiteral("/answer.txt"));
                             f.open(QIODevice::WriteOnly);
                             f.write(text.toUtf8());
                             g_done = 1;
                             app.quit();
                         });
        QObject::connect(&gen2, &SummaryGenerator::failed, &app,
                         [&](const QString &, const QString &reason) {
                             logState("FAILED", reason);
                             g_done = 2;
                             app.quit();
                         });
        g_clock.start();
        logState("START", QStringLiteral("generateAsync cues=%1").arg(cues.size()));
        gen2.generateAsync(video, cues);
        QTimer::singleShot(300000, &app, [&app]() { app.quit(); });
        app.exec();
        if (g_states)
            fclose(g_states);
        fprintf(stderr, "probe summary rc=%d\n", g_done);
        return g_done == 1 ? 0 : 1;
    }

    if (mode == QLatin1String("nocue")) {
        // 无字幕材料分支：清空内存字幕 → 提问应本地短路（"还没有字幕材料"），不发云端
        SubtitleStore::instance().setCues(video, {});
        agent.askAsync(video, QStringLiteral("现在这里在讲什么"), 300000);
        QTimer::singleShot(60000, &app, [&app]() { app.quit(); });
        app.exec();
        if (g_states)
            fclose(g_states);
        fprintf(stderr, "probe nocue rc=%d\n", g_done);
        return g_done == 1 ? 0 : 1;
    }

    if (mode == QLatin1String("aiclip")) {
        // AI 自动标签：全片断点识别（云端分段串行）
        AiClipFinder finder;
        QObject::connect(&finder, &AiClipFinder::stateChanged, &app, [](const QString &s) {
            logState("STATE", s);
        });
        QObject::connect(&finder, &AiClipFinder::finished, &app,
                         [&](const QString &, const QVector<QPair<qint64, QString>> &bounds) {
                             logState("FINISHED", QStringLiteral("clips=%1").arg(bounds.size()));
                             QFile f(dir + QStringLiteral("/clips.txt"));
                             f.open(QIODevice::WriteOnly);
                             qint64 prev = -1;
                             int bad = 0;
                             for (const auto &b : bounds) {
                                 if (b.first <= prev || b.first > horizon)
                                     ++bad; // 乱序/越界（相对前一条）
                                 prev = b.first;
                                 f.write(QStringLiteral("[%1] %2\n")
                                             .arg(LlmUtils::formatDuration(b.first / 1000), b.second)
                                             .toUtf8());
                             }
                             f.flush();
                             QFile s(dir + QStringLiteral("/summary.txt"));
                             s.open(QIODevice::WriteOnly);
                             s.write(QStringLiteral("clips=%1\nbad_order_or_range=%2\nelapsed_s=%3\n")
                                         .arg(bounds.size())
                                         .arg(bad)
                                         .arg(g_clock.elapsed() / 1000.0, 0, 'f', 1)
                                         .toUtf8());
                             g_done = bad == 0 ? 1 : 2;
                             app.quit();
                         });
        QObject::connect(&finder, &AiClipFinder::failed, &app,
                         [&](const QString &, const QString &reason) {
                             logState("FAILED", reason);
                             g_done = 2;
                             app.quit();
                         });
        g_clock.start();
        logState("START", QStringLiteral("findAsync cues=%1 dur=%2ms").arg(cues.size()).arg(horizon));
        finder.findAsync(video, cues, QString(), horizon);
        QTimer::singleShot(300000, &app, [&app]() { app.quit(); });
        app.exec();
        if (g_states)
            fclose(g_states);
        fprintf(stderr, "probe aiclip rc=%d\n", g_done);
        return g_done == 1 ? 0 : 1;
    }

    runAsk(app, video, dir, horizon);
    QTimer::singleShot(300000, &app, [&]() {
        logState("TIMEOUT", QString());
        app.quit();
    });
    app.exec();
    if (g_states)
        fclose(g_states);
    fprintf(stderr, "probe done rc=%d\n", g_done);
    return g_done == 1 ? 0 : 1;
}
