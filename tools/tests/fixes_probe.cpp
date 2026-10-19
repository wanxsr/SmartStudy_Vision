// ===== 五处循环修复的插桩自测探针（GUI 之外的真实代码路径）=====
// 链接 Debug 构建目录全量 obj（见 tools/fixes_probe.sh），按 argv[1] 分模式：
//   timeout  —— 拔网线等价物：本地 stall 服务器（接受连接永不响应）+ 传输超时 →
//               应报"请求超时"而非静默卡死；cancelReply 静默对照；SSE 正常响应对照
//               （验证 2026-10-13 的超时/取消分类修复）
//   seed     —— 断点续识别：存储已有部分字幕（0~25s）→ mock 引擎 startFor 锚 30s：
//               只补缺口、已识别区不重识别、全片覆盖后 recognitionComplete
//   polish   —— 移除课程时校对在途：cancelPolishFor 清计数后 polishSubtitles 能再次
//               提交并跑完置"已保存"（修复 purge 绕过 cancelPolishFor 的永久卡死）
//   export   —— ①导出进行中 Esc/close 应被拦；②第一步失败不得误删目标路径旧成片
//               （m_outTouched 守卫）；③损坏源任务应报失败结束而非悬挂
//   settings —— 设置→字体"字幕底部边距"改值→保存：QSettings 应写入新值（原永不上保存）
//   qsel     —— 任务队列多选在 reload（心跳触发）后保持（原塌缩成最后一行）
// QSettings 隔离：org/app=ZhiYingFixProbe，绝不碰用户真实配置。
#include "clipstore.h"
#include "exportdialog.h"
#include "historystore.h"
#include "livesubtitlecontroller.h"
#include "llmutils.h"
#include "settingsdialog.h"
#include "silencestore.h"
#include "subtitlecache.h"
#include "subtitlecoordinator.h"
#include "subtitlestore.h"
#include "subtitletypes.h"
#include "taskmanager.h"
#include "taskpanels.h"

#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QStandardPaths>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTableWidget>
#include <QTimeEdit>
#include <QTimer>
#include <functional>
#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool ok, const QString &detail = QString())
{
    std::printf("[%s] %s  %s\n", ok ? "PASS" : "FAIL", name, detail.toUtf8().constData());
    std::fflush(stdout);
    if (!ok)
        ++g_fail;
}

// 轮询等待条件成立（processEvents 驱动异步信号/定时器）
static bool waitUntil(const std::function<bool()> &cond, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        if (cond())
            return true;
    }
    return cond();
}

static QPushButton *buttonByText(QWidget *w, const QString &text)
{
    const auto btns = w->findChildren<QPushButton *>();
    for (QPushButton *b : btns)
        if (b->text() == text)
            return b;
    return nullptr;
}

static QCheckBox *checkBoxByPrefix(QWidget *w, const QString &prefix)
{
    const auto boxes = w->findChildren<QCheckBox *>();
    for (QCheckBox *b : boxes)
        if (b->text().startsWith(prefix))
            return b;
    return nullptr;
}

static bool anyLabelContains(QWidget *w, const QString &sub)
{
    const auto labels = w->findChildren<QLabel *>();
    for (QLabel *l : labels)
        if (l->text().contains(sub))
            return true;
    return false;
}

// ---------------------------------------------------------------- timeout
// stall 服务器：接受连接但一个字节都不回——等价"拔网线/路由黑洞"。
static QTcpServer *makeStallServer(QVector<QTcpSocket *> *kept)
{
    auto *srv = new QTcpServer();
    if (!srv->listen(QHostAddress::LocalHost)) {
        delete srv;
        return nullptr;
    }
    QObject::connect(srv, &QTcpServer::newConnection, srv, [srv, kept] {
        while (QTcpSocket *s = srv->nextPendingConnection()) {
            kept->append(s); // 只收下、不读不写——连接保持打开
            QObject::connect(s, &QTcpSocket::disconnected, s, &QTcpSocket::deleteLater);
        }
    });
    return srv;
}

static int runTimeout()
{
    // A. 传输超时 → fail 回调 + 中文超时文案（原 bug：静默吞掉 → 消费端 busy 永久卡死）
    {
        QVector<QTcpSocket *> kept;
        QTcpServer *stall = makeStallServer(&kept);
        if (!stall) {
            check("stall 服务器启动", false);
            return 1;
        }
        QElapsedTimer t;
        t.start();
        int okFired = 0, failFired = 0;
        QString failMsg;
        QEventLoop loop;
        LlmUtils::ChatParams p;
        p.timeoutMs = 3000;
        p.endpoint = QStringLiteral("http://127.0.0.1:%1/v1/chat/completions")
                         .arg(stall->serverPort());
        p.apiKey = QStringLiteral("probe");
        p.serviceLabel = QStringLiteral("探针stall");
        LlmUtils::postChat(QStringLiteral("ping"), p,
                           [&](const QString &) { ++okFired; loop.quit(); },
                           [&](const QString &m) { ++failFired; failMsg = m; loop.quit(); });
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        loop.exec();
        const qint64 ms = t.elapsed();
        check("超时→fail 回调（不再静默）", failFired == 1 && okFired == 0, failMsg);
        check("超时消息含「请求超时」", failMsg.contains(QStringLiteral("请求超时")), failMsg);
        check("超时按 3s 档触发（<8s）", ms < 8000, QStringLiteral("%1ms").arg(ms));
        delete stall;
    }
    // B. cancelReply → 两回调都不触发（静默契约；裸 abort 才会误报超时）
    {
        QVector<QTcpSocket *> kept;
        QTcpServer *stall = makeStallServer(&kept);
        if (!stall) {
            check("stall 服务器启动 2", false);
            return 1;
        }
        int fired = 0;
        QEventLoop loop;
        LlmUtils::ChatParams p;
        p.timeoutMs = 30000;
        p.endpoint = QStringLiteral("http://127.0.0.1:%1/v1/chat/completions")
                         .arg(stall->serverPort());
        p.apiKey = QStringLiteral("probe");
        QNetworkReply *reply = LlmUtils::postChat(
            QStringLiteral("ping"), p, [&](const QString &) { ++fired; loop.quit(); },
            [&](const QString &) { ++fired; loop.quit(); });
        QTimer::singleShot(500, &loop, [reply] { LlmUtils::cancelReply(reply); });
        QTimer::singleShot(3000, &loop, &QEventLoop::quit);
        loop.exec();
        check("取消→两回调均不触发（静默）", fired == 0);
        delete stall;
    }
    // C. SSE 正常响应 → ok 带全文（分类修复未伤及成功路径）
    {
        QTcpServer sse;
        if (!sse.listen(QHostAddress::LocalHost)) {
            check("SSE 服务器启动", false);
            return 1;
        }
        QObject::connect(&sse, &QTcpServer::newConnection, &sse, [&sse] {
            if (QTcpSocket *s = sse.nextPendingConnection()) {
                QObject::connect(s, &QTcpSocket::disconnected, s, &QTcpSocket::deleteLater);
                QTimer::singleShot(50, s, [s] {
                    // Connection: close + 主动断开：无 Content-Length 的流式响应
                    // 必须以关闭宣告结束，否则 Qt 一直等正文到超时
                    s->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                             "Connection: close\r\n\r\n"
                             "data: {\"choices\":[{\"delta\":{\"content\":\"你好，\"}}]}\n\n"
                             "data: {\"choices\":[{\"delta\":{\"content\":\"探针\"}}]}\n\n"
                             "data: [DONE]\n\n");
                    s->flush();
                    s->disconnectFromHost();
                });
            }
        });
        int okFired = 0, failFired = 0;
        QString okMsg;
        QEventLoop loop;
        LlmUtils::ChatParams p;
        p.timeoutMs = 8000;
        p.endpoint = QStringLiteral("http://127.0.0.1:%1/v1/chat/completions")
                         .arg(sse.serverPort());
        p.apiKey = QStringLiteral("probe");
        LlmUtils::postChat(QStringLiteral("ping"), p,
                           [&](const QString &t) { ++okFired; okMsg = t; loop.quit(); },
                           [&](const QString &) { ++failFired; loop.quit(); });
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        loop.exec();
        check("SSE 正常→ok 回调带全文", okFired == 1 && failFired == 0, okMsg);
    }
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- seed
// 断点续识别：已有 0~25s 字幕 → startFor 锚 30s → 只补 [25,60] 缺口。
int runSeed()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    if (work.isEmpty()) {
        check("FIXPROBE_WORK 已设置", false);
        return 2;
    }
    const QString vid = work + QStringLiteral("/seed_video.mp4");
    QSettings s;
    s.setValue(QStringLiteral("asr/engine"), QStringLiteral("mock")); // 恒就绪、毫秒级、按窗口产句

    QVector<Subtitle::Cue> seed;
    for (int i = 0; i < 7; ++i) {
        Subtitle::Cue c;
        c.start = i * 3500;
        c.end = c.start + 2800;
        c.text = QStringLiteral("已有进度句%1").arg(i);
        seed.append(c);
    }
    SubtitleStore::instance().setCues(vid, seed);

    LiveSubtitleController ctrl;
    QString completedPath, failedWhy;
    QEventLoop loop;
    QObject::connect(&ctrl, &LiveSubtitleController::recognitionComplete, &loop,
                     [&](const QString &p) { completedPath = p; loop.quit(); });
    QObject::connect(&ctrl, &LiveSubtitleController::recognitionFailed, &loop,
                     [&](const QString &, const QString &w) { failedWhy = w; loop.quit(); });
    ctrl.startFor(vid, 30000, 60000); // 从上次看到的位置续播锚点开始
    QTimer::singleShot(90000, &loop, &QEventLoop::quit);
    loop.exec();
    ctrl.stop();

    check("全片覆盖→recognitionComplete", !completedPath.isEmpty(), failedWhy);

    int inSeed = 0, inGap = 0;
    const QVector<Subtitle::Cue> all = SubtitleStore::instance().cues(vid);
    for (const Subtitle::Cue &c : all) {
        if (c.start < 25000)
            ++inSeed; // 种子区：重识别会加新句使计数变大
        else if (c.start < 60000)
            ++inGap; // 缺口区：应被 mock 补上
    }
    check("已识别区(0~25s)不重识别（仍 7 句）", inSeed == 7, QStringLiteral("%1").arg(inSeed));
    check("缺口(25~60s)已补上（≥4 句）", inGap >= 4, QStringLiteral("%1").arg(inGap));
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- subcancel
// 取消识别恢复快照：任务前存储已有字幕（磁盘缓存部分进度/用户编辑稿的语义）→
// mock 识别入队 → 运行中取消 → 原字幕与三级状态应被恢复。
// 原实现取消路径 removeCues 一刀切，把任务前就存在的字幕也从内存清掉了。
int runSubCancel()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    if (work.isEmpty()) {
        check("FIXPROBE_WORK 已设置", false);
        return 2;
    }
    const QString vid = work + QStringLiteral("/seed_video.mp4"); // 90s 真文件（时长探测/音轨预检用）
    QSettings s;
    s.setValue(QStringLiteral("asr/engine"), QStringLiteral("mock"));

    QVector<Subtitle::Cue> pre;
    Subtitle::Cue c0;
    c0.start = 10000;
    c0.end = 12500;
    c0.text = QStringLiteral("任务前的原有字幕");
    pre.append(c0);
    SubtitleStore::instance().setCues(vid, pre);
    SubtitleStore::instance().setRecognized(vid, true);
    SubtitleStore::instance().setComplete(vid, true);
    SubtitleStore::instance().setPolished(vid, false);

    TaskManager mgr;
    QEventLoop loop;
    QObject::connect(&mgr, &TaskManager::taskCompleted, &loop,
                     [&](int, const QString &, TaskOp op, bool, const QString &,
                         const QString &) {
                         if (op == TaskOp::Subtitle)
                             loop.quit();
                     });
    const auto res = mgr.addTasks({vid}, TaskOp::Subtitle);
    check("识别任务已入队并自动开跑", res.added == 1);
    if (res.added != 1)
        return 1;
    const int tid = mgr.tasks().constFirst().id;

    // 等进入 Running（mock 引擎整片 ~0.9s，窗口足够）
    qint64 waited = 0;
    while (waited < 10000) {
        QEventLoop spin;
        QTimer::singleShot(20, &spin, &QEventLoop::quit);
        spin.exec();
        waited += 20;
        const auto st = mgr.stateOf(tid);
        if (st && *st == TaskState::Running)
            break;
    }
    check("任务进入 Running", mgr.stateOf(tid) == TaskState::Running);
    // 让流式部分字幕落地（partial setCues 会覆盖掉原有字幕）
    QEventLoop spin;
    QTimer::singleShot(200, &spin, &QEventLoop::quit);
    spin.exec();

    mgr.cancelTask(tid);
    QTimer::singleShot(30000, &loop, &QEventLoop::quit);
    loop.exec(); // 等 taskCompleted（Cancelled 也发）

    const auto st = mgr.stateOf(tid);
    check("任务记为已取消", st && (*st == TaskState::Cancelled || *st == TaskState::Failed));

    const QVector<Subtitle::Cue> after = SubtitleStore::instance().cues(vid);
    bool restored = after.size() == 1 && after.constFirst().text == QStringLiteral("任务前的原有字幕")
                    && after.constFirst().start == 10000;
    check("取消后恢复任务前的原有字幕", restored,
          QStringLiteral("现在 %1 条").arg(after.size()));
    check("取消后 recognized 状态恢复", SubtitleStore::instance().isRecognized(vid));
    check("取消后 complete 状态恢复", SubtitleStore::instance().isComplete(vid));
    check("取消后 polished 状态恢复", !SubtitleStore::instance().isPolished(vid));
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- mockload
// 模拟引擎污染自愈：①引擎切真后 mock 成稿不得再装载（清除缓存+按无字幕处理）；
// ②mock 引擎的识别结果不得持久化成稿；③引擎仍是 mock 时演示语义保持（可装载）。
// 背景：2026-10-19 猴博士.mp4 被 mock 演示句固化成“已保存成稿”，字幕面板一直显示默认句。
int runMockLoad()
{
    QSettings s;
    // 须用真实存在的文件：SubtitleCache 的 tryLoad 有 size/mtime 新鲜度校验，
    // 不存在的路径（X:/...）写入后必被“视频已变化”分支删除
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    if (work.isEmpty()) {
        check("FIXPROBE_WORK 已设置", false);
        return 2;
    }
    const QString P = work + QStringLiteral("/seed_video.mp4");
    SubtitleStore::instance().removeCues(P);
    SubtitleCache::remove(P);

    QVector<Subtitle::Cue> cues;
    const QStringList texts = {QStringLiteral("同学们好，欢迎来到本节课程。"),
                               QStringLiteral("上一讲我们学习了基础知识。"),
                               QStringLiteral("今天的内容会围绕核心概念展开。")};
    for (int i = 0; i < texts.size(); ++i) {
        Subtitle::Cue c;
        c.start = i * 4000;
        c.end = c.start + 3200;
        c.text = texts.at(i);
        cues.append(c);
    }

    SubtitleCoordinator::Context ctx;
    ctx.currentVideoPath = [] { return QString(); };
    ctx.playheadMs = [] { return qint64(0); };
    ctx.mediaDurationMs = [] { return qint64(60000); };
    ctx.subtitlesEnabled = [] { return true; };
    ctx.courseContains = [](const QString &) { return true; };
    ctx.confirmModelSwitch = [](const QString &, const QString &) { return true; };
    ctx.onModelWipe = [](const QString &) {};
    ctx.enqueue = [](const QStringList &, TaskOp, const QString &, bool) { return 1; };
    TaskManager mgr;
    LiveSubtitleController live;
    SubtitleCoordinator coord(ctx, &mgr, &live);

    // ① 引擎已切真：mock 成稿被拒装并清除
    s.setValue(QStringLiteral("asr/engine"), QStringLiteral("sensevoice"));
    SubtitleCache::write(P, cues, QStringLiteral("mock"), true, true, false);
    coord.ensureCachedSubtitles(P);
    check("引擎切真后 mock 成稿不装载",
          !SubtitleStore::instance().hasCues(P));
    bool rowGone = !SubtitleCache::tryLoad(P, nullptr, nullptr);
    check("引擎切真后 mock 缓存行已清除", rowGone);

    // ② 持久化门：store 标记 mock 时 persist 不落库
    SubtitleStore::instance().setCues(P, cues);
    SubtitleStore::instance().setSubtitleModel(P, QStringLiteral("mock"));
    coord.persistSubtitles(P);
    check("mock 识别结果不持久化成稿", !SubtitleCache::tryLoad(P, nullptr, nullptr));

    // ③ 真引擎的成稿照常落库（守卫不误伤）
    SubtitleStore::instance().setSubtitleModel(P, QStringLiteral("sensevoice"));
    coord.persistSubtitles(P);
    QVector<Subtitle::Cue> back;
    QString modelBack;
    check("真引擎成稿照常持久化",
          SubtitleCache::tryLoad(P, &back, &modelBack) && back.size() == 3
              && modelBack == QLatin1String("sensevoice"));

    // ④ 引擎仍是 mock：演示语义保持（mock 成稿可装载，供演示使用）
    s.setValue(QStringLiteral("asr/engine"), QStringLiteral("mock"));
    SubtitleCache::write(P, cues, QStringLiteral("mock"), true, true, false);
    SubtitleStore::instance().removeCues(P);
    coord.ensureCachedSubtitles(P);
    check("引擎仍为 mock 时演示成稿可装载",
          SubtitleStore::instance().hasCues(P)
              && SubtitleStore::instance().cues(P).size() == 3);

    // 收尾
    SubtitleStore::instance().removeCues(P);
    SubtitleCache::remove(P);
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- polish
// purge 场景：校对在跑时移除课程（cancelPolishFor）→ 重新加入 → 应能补跑优化并置已保存。
int runPolish()
{
    const QString root = qEnvironmentVariable("FIXPROBE_ROOT");
    if (root.isEmpty()) {
        check("FIXPROBE_ROOT 已设置", false);
        return 2;
    }
    QSettings s;
    s.setValue(QStringLiteral("llm/cli"), root + QStringLiteral("/tools/llama/llama-cli.exe"));
    s.setValue(QStringLiteral("llm/polishModel"),
               root + QStringLiteral("/tools/llama/qwen2.5-1.5b-instruct-q4_k_m.gguf"));
    s.setValue(QStringLiteral("llm/autoPolish"), true);

    const QString P = QStringLiteral("X:/fixprobe_polish_video.mp4"); // 假路径：校对纯文本不需文件
    QVector<Subtitle::Cue> cues;
    const QStringList texts = { QStringLiteral("今天我们讲编意环境"),
                                QStringLiteral("首先安装编译器"),
                                QStringLiteral("然后写第一个程序"),
                                QStringLiteral("注意分号不能少"),
                                QStringLiteral("变量要先声名"),
                                QStringLiteral("最后运行程序") };
    for (int i = 0; i < texts.size(); ++i) {
        Subtitle::Cue c;
        c.start = i * 4000;
        c.end = c.start + 3200;
        c.text = texts.at(i);
        cues.append(c);
    }
    SubtitleStore::instance().setCues(P, cues);
    SubtitleStore::instance().setComplete(P, false);
    SubtitleStore::instance().setPolished(P, false);

    SubtitleCoordinator::Context ctx;
    ctx.currentVideoPath = [&] { return P; };
    ctx.playheadMs = [] { return qint64(0); };
    ctx.mediaDurationMs = [] { return qint64(60000); };
    ctx.subtitlesEnabled = [] { return true; };
    ctx.courseContains = [](const QString &) { return true; };
    ctx.confirmModelSwitch = [](const QString &, const QString &) { return true; };
    ctx.onModelWipe = [](const QString &) {};
    ctx.enqueue = [](const QStringList &, TaskOp, const QString &, bool) { return 1; };

    TaskManager mgr;
    LiveSubtitleController live;
    SubtitleCoordinator coord(ctx, &mgr, &live);

    if (!coord.polishUsable()) {
        check("校对器可用（cli+1.5B 模型）", false,
              QStringLiteral("polishUsable=false：%1 / %2")
                  .arg(s.value(QStringLiteral("llm/cli")).toString(),
                       s.value(QStringLiteral("llm/polishModel")).toString()));
        return 1;
    }
    check("校对器可用（cli+1.5B 模型）", true);

    coord.polishSubtitles(P);  // 提交整片（1 块，在跑）→ 计数=1
    coord.cancelPolishFor(P);  // 修复点：purge 走这里——作废块 + 清计数
    coord.polishSubtitles(P);  // 重新加入后：必须能再次提交（旧 bug 在此被计数守卫永久挡住）

    // 等 onChunkFinished 全块结束 → setComplete(true)+固化。1.5B 单块上限 4 分钟。
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (SubtitleStore::instance().isComplete(P))
            loop.quit();
    });
    poll.start(500);
    QTimer::singleShot(240000, &loop, &QEventLoop::quit);
    loop.exec();

    check("取消后重新提交→优化跑完置「已保存」", SubtitleStore::instance().isComplete(P));
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- export
int runExport()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    if (work.isEmpty()) {
        check("FIXPROBE_WORK 已设置", false);
        return 2;
    }
    const QString srcGood = work + QStringLiteral("/src_good.mp4");
    const QString srcCorrupt = work + QStringLiteral("/src_corrupt.mp4");
    if (!QFileInfo::exists(srcGood)) {
        check("测试素材存在（先跑脚本准备）", false, srcGood);
        return 2;
    }

    // ---- T1：导出进行中 Esc/close 被拦；取消后恢复关窗 ----
    {
        const QString out1 = work + QStringLiteral("/t1_out.mp4");
        QFile::remove(out1);
        ExportDialog d(srcGood, 90000);
        d.findChildren<QLineEdit *>().constFirst()->setText(out1);
        QCheckBox *enh = checkBoxByPrefix(&d, QStringLiteral("画质增强"));
        check("T1 找到画质增强勾选", enh);
        if (!enh)
            return 1;
        enh->setChecked(true); // 强制重编码 → 第一步跑得足够久，拦得住
        d.show();
        QPushButton *run = buttonByText(&d, QStringLiteral("开始导出"));
        QPushButton *cancel = buttonByText(&d, QStringLiteral("取消"));
        run->click();
        check("T1 导出已开跑（运行中禁止再点）", waitUntil([&] { return !run->isEnabled(); }, 5000));
        // Esc 按键（QDialog::keyPressEvent → reject()，比直呼 protected 的 reject 更真实）
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&d, &esc);
        check("T1 进行中 Esc 被拦（状态栏提示先取消）",
              anyLabelContains(&d, QStringLiteral("先点「取消」")));
        check("T1 进行中 close() 被拦", !d.close());
        cancel->click();
        check("T1 取消后恢复可关窗",
              waitUntil([&] { return run->isEnabled(); }, 30000) && d.close());
    }

    // ---- T2：跳过静音多步任务第一步失败 → 目标路径旧成片不得被误删 ----
    {
        SilenceRange r1, r2;
        r1.start = 15000;
        r1.end = 30000;
        r2.start = 60000;
        r2.end = 70000;
        SilenceStore::instance().setRanges(srcCorrupt, { r1, r2 });

        const QString oldOut = work + QStringLiteral("/old_output.mp4");
        {
            QFile f(oldOut);
            f.open(QIODevice::WriteOnly | QIODevice::Truncate);
            f.write("OLD-MASTERPIECE");
        }
        ExportDialog d2(srcCorrupt, 90000);
        d2.findChildren<QLineEdit *>().constFirst()->setText(oldOut);
        QCheckBox *skip = checkBoxByPrefix(&d2, QStringLiteral("跳过静音段"));
        check("T2 找到跳过静音勾选", skip);
        if (!skip)
            return 1;
        skip->setChecked(true); // 多步计划：截段×3 → 拼接；第一步即失败
        d2.show();
        // 目标文件已存在 → 覆盖确认框：自动点「Yes」
        QTimer::singleShot(300, [] {
            if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                if (auto *yes = mb->button(QMessageBox::Yes))
                    yes->click();
            }
        });
        QPushButton *run = buttonByText(&d2, QStringLiteral("开始导出"));
        run->click();
        // 损坏源 → 截段步骤立刻失败；失败/回退结束后 run 按钮恢复可用
        const bool finished = waitUntil([&] { return run->isEnabled(); }, 60000);
        check("T2 损坏源任务报失败结束（不悬挂）", finished);
        check("T2 状态栏显示失败", anyLabelContains(&d2, QStringLiteral("导出失败")));
        QFile f(oldOut);
        f.open(QIODevice::ReadOnly);
        const QByteArray content = f.readAll();
        check("T2 第一步失败不误删旧成片", content == QByteArray("OLD-MASTERPIECE"),
              QString::fromUtf8(content));
        d2.close();
    }
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- settings
int runSettings()
{
    const QList<ShortcutRow> rows;
    SettingsDialog dlg(rows);

    QSpinBox *margin = nullptr;
    const auto spins = dlg.findChildren<QSpinBox *>();
    for (QSpinBox *sb : spins)
        if (sb->suffix() == QStringLiteral(" px") && sb->minimum() == 0 && sb->maximum() == 200)
            margin = sb;
    check("找到「字幕底部边距」旋钮", margin);
    if (!margin)
        return 1;

    margin->setValue(77); // 修复点：valueChanged → m_margin 同步（原漏 connect 永不上保存）
    QPushButton *save = buttonByText(&dlg, QStringLiteral("保存"));
    check("找到「保存」按钮", save);
    if (!save)
        return 1;
    save->click(); // save()+accept()

    QSettings s;
    const int v = s.value(QStringLiteral("subtitle/bottomMargin"), -1).toInt();
    check("边距 77 已写入 QSettings", v == 77, QStringLiteral("%1").arg(v));
    check("AppSettings 读回一致", AppSettings::subtitleBottomMargin() == 77,
          QStringLiteral("%1").arg(AppSettings::subtitleBottomMargin()));
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- qsel
int runQsel()
{
    TaskManager mgr;
    TaskQueuePanel panel(&mgr);
    panel.resize(900, 320);
    panel.show();
    QTableWidget *table = panel.findChild<QTableWidget *>();
    check("找到任务表", table);
    if (!table)
        return 1;

    QStringList paths;
    for (int i = 0; i < 4; ++i)
        paths << QStringLiteral("X:/fixprobe_qsel_%1.mp4").arg(i);
    mgr.addTasks(paths, TaskOp::Clip);
    check("任务表载入 4 行", waitUntil([&] { return table->rowCount() >= 4; }, 3000));

    // Ctrl 风格逐行累加多选（与用户按住 Ctrl 点选同语义）
    QItemSelectionModel *sel = table->selectionModel();
    for (int r = 0; r < 4; ++r)
        sel->select(table->model()->index(r, 0),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
    check("多选 4 行生效", sel->selectedRows().size() == 4,
          QStringLiteral("%1").arg(sel->selectedRows().size()));

    // 追加任务 → tasksChanged → reload 全表重载（旧 bug 在此把多选塌缩成最后一行）
    mgr.addTasks({ QStringLiteral("X:/fixprobe_qsel_9.mp4") }, TaskOp::Clip);
    check("追加后表载入第 5 行", waitUntil([&] { return table->rowCount() >= 5; }, 3000));
    QCoreApplication::processEvents();
    check("重载后多选保持 4 行", sel->selectedRows().size() == 4,
          QStringLiteral("%1").arg(sel->selectedRows().size()));
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- settings2
// 保存→重开对话框的完整往返：值持久化后新对话框应从设置装载同一值。
int runSettings2()
{
    const QList<ShortcutRow> rows;
    // 第一遍：改边距为 55 并保存
    {
        SettingsDialog dlg(rows);
        QSpinBox *margin = nullptr;
        for (QSpinBox *sb : dlg.findChildren<QSpinBox *>())
            if (sb->suffix() == QStringLiteral(" px") && sb->minimum() == 0
                && sb->maximum() == 200)
                margin = sb;
        if (!margin) {
            check("S2 找到边距旋钮", false);
            return 1;
        }
        margin->setValue(55);
        QPushButton *save = buttonByText(&dlg, QStringLiteral("保存"));
        if (!save) {
            check("S2 找到保存按钮", false);
            return 1;
        }
        save->click();
    }
    // 第二遍：新对话框应从 QSettings 装载 55（持久化+装载链路）
    {
        SettingsDialog dlg2(rows);
        QSpinBox *margin2 = nullptr;
        for (QSpinBox *sb : dlg2.findChildren<QSpinBox *>())
            if (sb->suffix() == QStringLiteral(" px") && sb->minimum() == 0
                && sb->maximum() == 200)
                margin2 = sb;
        check("S2 重开后边距回读 55", margin2 && margin2->value() == 55,
              margin2 ? QString::number(margin2->value()) : QString());
    }
    check("S2 AppSettings 读回一致", AppSettings::subtitleBottomMargin() == 55);
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- export2
// 导出成功组合矩阵：六种勾选/范围组合逐个真跑 ffmpeg，产物应存在且状态为完成；
// 外加两个即时守卫（目标=源 / 输出目录不存在）。
static bool runExportCombo(const QString &src, const QString &out, const QStringList &checkPrefixes,
                           bool customRange, int startSec, int endSec)
{
    ExportDialog d(src, 90000);
    d.findChildren<QLineEdit *>().constFirst()->setText(out);
    for (const QString &p : checkPrefixes) {
        QCheckBox *cb = checkBoxByPrefix(&d, p);
        if (!cb)
            return false;
        cb->setChecked(true);
    }
    if (customRange) {
        const auto edits = d.findChildren<QTimeEdit *>();
        if (edits.size() < 2)
            return false;
        const auto rbs = d.findChildren<QRadioButton *>();
        for (QRadioButton *rb : rbs)
            if (rb->text() == QStringLiteral("自定义起止"))
                rb->setChecked(true);
        edits.at(0)->setTime(QTime(0, 0, startSec / 60, (startSec % 60) * 1000));
        edits.at(1)->setTime(QTime(0, 0, endSec / 60, (endSec % 60) * 1000));
    }
    d.show();
    QPushButton *run = buttonByText(&d, QStringLiteral("开始导出"));
    run->click();
    const bool done = waitUntil([&] { return run->isEnabled(); }, 180000);
    const bool ok = done && anyLabelContains(&d, QStringLiteral("导出完成"));
    d.close();
    d.deleteLater();
    QCoreApplication::processEvents();
    return ok && QFileInfo::exists(out) && QFileInfo(out).size() > 0;
}

int runExport2()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    if (work.isEmpty()) {
        check("FIXPROBE_WORK 已设置", false);
        return 2;
    }
    const QString src = work + QStringLiteral("/src_good.mp4");
    if (!QFileInfo::exists(src)) {
        check("测试素材存在", false, src);
        return 2;
    }
    // 烧录用种子字幕（对 A~D 无影响：只影响 burn 勾选可用性）
    QVector<Subtitle::Cue> cues;
    for (int i = 0; i < 12; ++i) {
        Subtitle::Cue c;
        c.start = i * 5000;
        c.end = c.start + 4000;
        c.text = QStringLiteral("矩阵测试句%1").arg(i);
        cues.append(c);
    }
    SubtitleStore::instance().setCues(src, cues);

    // 即时守卫：目标=源 / 目录不存在（不启动 ffmpeg，点一次就回）
    {
        ExportDialog g(src, 90000);
        g.findChildren<QLineEdit *>().constFirst()->setText(src);
        g.show();
        buttonByText(&g, QStringLiteral("开始导出"))->click();
        check("X1 目标=源被拦", anyLabelContains(&g, QStringLiteral("不能与源视频相同")));
        g.findChildren<QLineEdit *>().constFirst()->setText(QStringLiteral("Z:/no_such_dir/o.mp4"));
        buttonByText(&g, QStringLiteral("开始导出"))->click();
        check("X2 目录不存在被拦", anyLabelContains(&g, QStringLiteral("输出目录不存在")));
        g.close();
    }

    struct Combo
    {
        const char *name;
        QStringList checks;
        bool custom;
        int s0, s1;
    };
    const QVector<Combo> combos = {
        { "A 整段无选项(纯复制)", {}, false, 0, 0 },
        { "B 只降噪", { QStringLiteral("降噪") }, false, 0, 0 },
        { "C 只增强", { QStringLiteral("画质增强") }, false, 0, 0 },
        { "D 增强+降噪+范围10~50s",
         { QStringLiteral("画质增强"), QStringLiteral("降噪") }, true, 10, 50 },
        { "E 烧录字幕整段", { QStringLiteral("烧录字幕") }, false, 0, 0 },
        { "F 烧录+范围20~40s", { QStringLiteral("烧录字幕") }, true, 20, 40 },
    };
    for (const Combo &c : combos) {
        const QString out = work + QStringLiteral("/m_%1.mp4").arg(c.name);
        QFile::remove(out);
        const bool ok = runExportCombo(src, out, c.checks, c.custom, c.s0, c.s1);
        check(c.name, ok);
    }
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- qsel2
// TaskManager::moveTasks 语义真跑：Denoise（真 ffmpeg，数秒）当运行中阻塞 + 5 条 Clip 排队。
// 验证：运行中不被越过、移动块保持相对顺序、插入点扣除前移、单任务取消杀进度队列继续。
int runQsel2()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    const QString vid = work + QStringLiteral("/src_good.mp4");
    if (!QFileInfo::exists(vid)) {
        check("qsel2 素材存在", false, vid);
        return 2;
    }
    TaskManager mgr;
    auto idsOf = [&mgr]() {
        QList<int> ids;
        for (const TaskItem &t : mgr.tasks())
            ids.append(t.id);
        return ids;
    };
    QString names;
    auto orderDump = [&mgr]() {
        QStringList ops;
        for (const TaskItem &t : mgr.tasks())
            ops.append(QString::number(t.id));
        return ops.join(QStringLiteral(","));
    };

    const TaskAddResult dres = mgr.addTasks({ vid }, TaskOp::Denoise);
    check("qsel2 降噪任务已加入并运行", dres.added == 1 && mgr.tasks().constFirst().state == TaskState::Running);

    QStringList clips;
    for (int i = 0; i < 5; ++i)
        clips << QStringLiteral("X:/fixprobe_q2_%1.mp4").arg(i);
    mgr.addTasks(clips, TaskOp::Clip);
    check("qsel2 5 条 Clip 排队（运行中不被抢占）",
          mgr.tasks().size() == 6 && mgr.tasks().at(1).state == TaskState::Queued);

    const QList<int> ids = idsOf();
    const int clip0 = ids.at(1), clip1 = ids.at(2), clip2 = ids.at(3), clip3 = ids.at(4),
              clip4 = ids.at(5);
    // 拖 {c3,c4} 到行 2（c1 前）：期望 [denoise, c0, c3, c4, c1, c2]
    mgr.moveTasks({ clip3, clip4 }, 2);
    QList<int> after1 = idsOf();
    check("qsel2 移动块保序+插入点正确",
          after1 == (QList<int>{ ids.at(0), clip0, clip3, clip4, clip1, clip2 }), orderDump());
    // 试图拖 c1 到行 0（运行中之前）：应被钳到运行中之后（行 1）
    mgr.moveTasks({ clip1 }, 0);
    QList<int> after2 = idsOf();
    check("qsel2 不可插到运行中之前",
          after2 == (QList<int>{ ids.at(0), clip1, clip0, clip3, clip4, clip2 }), orderDump());

    // 取消运行中的降噪：杀进度、记已取消、队列继续下一条
    mgr.cancelTask(ids.at(0));
    QEventLoop loop;
    QTimer poll;
    int polls = 0;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        bool settled = true;
        for (const TaskItem &t : mgr.tasks()) {
            if (t.op == TaskOp::Clip && t.state != TaskState::Ok && t.state != TaskState::Failed)
                settled = false;
        }
        if (settled || ++polls > 240)
            loop.quit();
    });
    poll.start(500);
    QTimer::singleShot(120000, &loop, &QEventLoop::quit);
    loop.exec();

    const TaskItem *den = nullptr;
    for (const TaskItem &t : mgr.tasks())
        if (t.op == TaskOp::Denoise)
            den = &t;
    check("qsel2 取消后降噪任务记为取消/失败且不在运行", den && den->state != TaskState::Running);
    bool allClipsSettled = true;
    for (const TaskItem &t : mgr.tasks())
        if (t.op == TaskOp::Clip && t.state != TaskState::Ok && t.state != TaskState::Failed)
            allClipsSettled = false;
    check("qsel2 取消后队列继续跑完 5 条 Clip", allClipsSettled);
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- db5
// 数据层容错：①整库损坏→优雅失败不崩溃；②cues_json 垃圾→tryLoad 失败且记录被清；
// ③视频 mtime 变化→缓存作废自删；④clips_json 垃圾→空列表不崩溃。
int runDb5()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    // ① 整库损坏：给专用 org 预置垃圾 history.db，再实例化 HistoryStore
    {
        QCoreApplication::setOrganizationName(QStringLiteral("ZhiYingDb5Bad"));
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(dir);
        QFile bad(dir + QStringLiteral("/history.db"));
        bad.open(QIODevice::WriteOnly | QIODevice::Truncate);
        bad.write("this is definitely not a sqlite database");
        bad.close();
        HistoryStore::instance().shutdown();
        QVector<Subtitle::Cue> cues;
        QString model;
        const bool ok = SubtitleCache::tryLoad(QStringLiteral("X:/db5_bad.mp4"), &cues, &model);
        check("db5 整库损坏→tryLoad 优雅 false（不崩溃）", !ok && cues.isEmpty());
        HistoryStore::instance().shutdown();
        QDir(dir).removeRecursively();
        QCoreApplication::setOrganizationName(QStringLiteral("ZhiYingFixProbe"));
    }
    // ② cues_json 垃圾：新鲜度检查通过但内容解析全败 → tryLoad false 且记录被清
    const QString vid = work + QStringLiteral("/src_good.mp4");
    {
        QVector<Subtitle::Cue> cues;
        Subtitle::Cue c;
        c.start = 0;
        c.end = 1000;
        c.text = QStringLiteral("db5种子");
        cues.append(c);
        SubtitleStore::instance().setCues(vid, cues);
        SubtitleCache::write(vid, cues, QStringLiteral("probe"), true, true, true);
        QFileInfo fi(vid);
        HistoryStore::instance().setSubtitleText(vid, fi.size(),
                                                 fi.lastModified().toMSecsSinceEpoch(),
                                                 QStringLiteral("probe"),
                                                 QStringLiteral("garbage{{{not-json"), true, true,
                                                 true);
        QVector<Subtitle::Cue> out;
        QString model;
        const bool ok = SubtitleCache::tryLoad(vid, &out, &model);
        SubtitleTextRecord rec;
        const bool rowGone = !HistoryStore::instance().subtitleTextFor(vid, &rec);
        check("db5 cues_json 垃圾→tryLoad false", !ok && out.isEmpty());
        check("db5 cues_json 垃圾→损坏记录已被清理", rowGone);
    }
    // ③ 视频被改动（mtime 后移 1 小时）→ 缓存作废自删
    {
        QVector<Subtitle::Cue> cues;
        Subtitle::Cue c;
        c.start = 0;
        c.end = 1000;
        c.text = QStringLiteral("db5新鲜");
        cues.append(c);
        SubtitleStore::instance().setCues(vid, cues);
        SubtitleCache::write(vid, cues, QStringLiteral("probe"), true, true, true);
        const QFileInfo fi(vid);
        { QFile tf(vid); tf.open(QIODevice::ReadWrite); tf.setFileTime(fi.lastModified().addSecs(3600), QFile::FileModificationTime); tf.close(); }
        QVector<Subtitle::Cue> out;
        QString model;
        const bool ok = SubtitleCache::tryLoad(vid, &out, &model);
        SubtitleTextRecord rec;
        const bool rowGone = !HistoryStore::instance().subtitleTextFor(vid, &rec);
        check("db5 视频 mtime 变化→缓存作废", !ok && out.isEmpty());
        check("db5 视频改动后旧缓存自删", rowGone);
        { QFile tf(vid); tf.open(QIODevice::ReadWrite); tf.setFileTime(QDateTime::currentDateTime(), QFile::FileModificationTime); tf.close(); }
    }
    // ④ clips_json 垃圾 → 空列表不崩溃
    {
        const QString p = QStringLiteral("X:/db5_clips.mp4");
        HistoryStore::instance().setClips(p, QStringLiteral("{{{garbage clips json"));
        const QVector<Clip> got = ClipStore::instance().clips(p);
        check("db5 clips_json 垃圾→空列表不崩溃", got.isEmpty());
        HistoryStore::instance().removeClips(p);
    }
    SubtitleStore::instance().removeCues(vid);
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- fuzz6
// 边界输入模糊：parseSrt 各种畸形输入应产出空/合理结果，绝不崩溃或产出非法 cue。
int runFuzz6()
{
    struct Case
    {
        const char *name;
        QByteArray data;
    };
    QVector<Case> cases = {
        { "空输入", QByteArray() },
        { "纯垃圾", QByteArray("this is not srt at all {{{") },
        { "缺箭头", QByteArray("1\n00:00:01,000 00:00:02,000\n hello\n\n") },
        { "负时间", QByteArray("1\n-00:00:01,000 --> 00:00:02,000\n hello\n\n") },
        { "起始>结束", QByteArray("1\n00:00:05,000 --> 00:00:01,000\n hello\n\n") },
        { "超大时间", QByteArray("1\n999:99:99,999 --> 999:99:99,999\n x\n\n") },
        { "缺序号", QByteArray("00:00:01,000 --> 00:00:02,000\n hello\n\n") },
        { "空文本", QByteArray("1\n00:00:01,000 --> 00:00:02,000\n\n\n") },
        { "BOM+CRLF",
         QByteArray("\xEF\xBB\xBF1\r\n00:00:01,000 --> 00:00:02,000\r\n hi\r\n\r\n") },
        { "截断尾部", QByteArray("1\n00:00:01,000 --> 00:00:02,000\n hi\n\n2\n00:00") },
    };
    cases.append({ "超长行压栈",
                   QByteArray("1\n00:00:01,000 --> 00:00:02,000\n ") + QByteArray(4000, 'x') });
    for (const Case &c : cases) {
        const QVector<Subtitle::Cue> out = Subtitle::parseSrt(c.data);
        bool sane = true;
        for (const Subtitle::Cue &cue : out)
            if (!cue.isValid() || cue.start < 0 || cue.end <= cue.start)
                sane = false;
        check(qPrintable(QStringLiteral("fuzz6 %1").arg(c.name)), sane,
              QStringLiteral("产出 %1 条").arg(out.size()));
    }
    // 合法输入不误伤
    const QVector<Subtitle::Cue> good = Subtitle::parseSrt(
        QByteArray("1\n00:00:01,000 --> 00:00:02,500\n hello world\n\n"));
    check("fuzz6 合法 SRT 正常解析", good.size() == 1 && good.constFirst().start == 1000
                                            && good.constFirst().end == 2500);
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- seed6
// 静音视频 + 真 SenseVoice 引擎：整窗无人声 → 应干净报 failed（不挂起、不假完成）。
int runSeed6()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    const QString vid = work + QStringLiteral("/silent.mp4");
    if (!QFileInfo::exists(vid)) {
        check("seed6 静音素材存在", false, vid);
        return 2;
    }
    QSettings s;
    s.setValue(QStringLiteral("asr/engine"), QStringLiteral("sensevoice"));

    LiveSubtitleController ctrl;
    QString failedWhy, completedPath;
    QEventLoop loop;
    QObject::connect(&ctrl, &LiveSubtitleController::recognitionComplete, &loop,
                     [&](const QString &p) { completedPath = p; loop.quit(); });
    QObject::connect(&ctrl, &LiveSubtitleController::recognitionFailed, &loop,
                     [&](const QString &, const QString &w) { failedWhy = w; loop.quit(); });
    ctrl.startFor(vid, 0, 30000);
    QTimer::singleShot(120000, &loop, &QEventLoop::quit);
    loop.exec();
    ctrl.stop();

    check("seed6 纯静音→明确 failed（不假完成）", completedPath.isEmpty() && !failedWhy.isEmpty(),
          failedWhy);
    check("seed6 不产出字幕", SubtitleStore::instance().cues(vid).isEmpty());
    SubtitleStore::instance().removeCues(vid);
    return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- fx9
// 导出失败注入：①坏 ffmpeg 路径（QProcess FailedToStart）→ 报错结束不悬挂、可关窗；
// ②输出目录指向一个文件 → 前置守卫拦下；③恢复后正常导出不误伤。
int runFx9()
{
    const QString work = qEnvironmentVariable("FIXPROBE_WORK");
    const QString src = work + QStringLiteral("/src_good.mp4");
    if (!QFileInfo::exists(src)) {
        check("fx9 素材存在", false, src);
        return 2;
    }
    QSettings s;
    // ① 坏 ffmpeg 路径 → FailedToStart 走 errorOccurred 合成 onFinished
    s.setValue(QStringLiteral("ffmpeg/path"), QStringLiteral("Z:/no_such_ffmpeg.exe"));
    {
        ExportDialog d(src, 90000);
        const QString out = work + QStringLiteral("/fx9_out.mp4");
        d.findChildren<QLineEdit *>().constFirst()->setText(out);
        d.show();
        QPushButton *run = buttonByText(&d, QStringLiteral("开始导出"));
        run->click();
        const bool settled = waitUntil([&] { return run->isEnabled(); }, 30000);
        check("fx9 坏 ffmpeg 路径→任务报错结束（不悬挂）", settled);
        check("fx9 状态栏有失败说明",
              anyLabelContains(&d, QStringLiteral("失败"))
                  || anyLabelContains(&d, QStringLiteral("ffmpeg")));
        check("fx9 报错后可关窗", d.close());
    }
    s.remove(QStringLiteral("ffmpeg/path")); // 恢复（空 → findFfmpeg 走 PATH）
    // ② 输出目录指向一个文件：QDir::exists 为真但写探针失败 → 「不可写」
    {
        ExportDialog d(src, 90000);
        d.findChildren<QLineEdit *>().constFirst()->setText(src + QStringLiteral("/out.mp4"));
        d.show();
        buttonByText(&d, QStringLiteral("开始导出"))->click();
        check("fx9 输出目录指向文件被拦",
              anyLabelContains(&d, QStringLiteral("输出目录")));
        d.close();
    }
    // ③ 恢复后正常导出（守卫/注入不误伤正常路径）
    {
        const QString out = work + QStringLiteral("/fx9_out2.mp4");
        QFile::remove(out);
        ExportDialog d(src, 90000);
        d.findChildren<QLineEdit *>().constFirst()->setText(out);
        d.show();
        QPushButton *run = buttonByText(&d, QStringLiteral("开始导出"));
        run->click();
        const bool done = waitUntil([&] { return run->isEnabled(); }, 120000);
        check("fx9 恢复后正常导出",
              done && anyLabelContains(&d, QStringLiteral("导出完成")) && QFileInfo::exists(out));
        d.close();
    }
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    // 隔离：所有 QSettings / HistoryStore(DB) 都落在探针专属作用域
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYingFixProbe"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYingFixProbe"));

    const QString mode = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();
    if (mode == QStringLiteral("timeout"))
        return runTimeout();
    if (mode == QStringLiteral("seed"))
        return runSeed();
    if (mode == QStringLiteral("subcancel"))
        return runSubCancel();
    if (mode == QStringLiteral("mockload"))
        return runMockLoad();
    if (mode == QStringLiteral("polish"))
        return runPolish();
    if (mode == QStringLiteral("export"))
        return runExport();
    if (mode == QStringLiteral("settings"))
        return runSettings();
    if (mode == QStringLiteral("qsel"))
        return runQsel();
    if (mode == QStringLiteral("settings2"))
        return runSettings2();
    if (mode == QStringLiteral("qsel2"))
        return runQsel2();
    if (mode == QStringLiteral("export2"))
        return runExport2();
    if (mode == QStringLiteral("fuzz6"))
        return runFuzz6();
    if (mode == QStringLiteral("seed6"))
        return runSeed6();
    if (mode == QStringLiteral("fx9"))
        return runFx9();
    if (mode == QStringLiteral("db5"))
        return runDb5();
    std::fprintf(stderr,
                 "usage: fixes_probe timeout|seed|polish|export|settings|qsel|settings2|export2|qsel2|db5\n");
    return 2;
}
