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
#include "exportdialog.h"
#include "livesubtitlecontroller.h"
#include "llmutils.h"
#include "settingsdialog.h"
#include "silencestore.h"
#include "subtitlecoordinator.h"
#include "subtitlestore.h"
#include "subtitletypes.h"
#include "taskmanager.h"
#include "taskpanels.h"

#include <QApplication>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTableWidget>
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
    if (mode == QStringLiteral("polish"))
        return runPolish();
    if (mode == QStringLiteral("export"))
        return runExport();
    if (mode == QStringLiteral("settings"))
        return runSettings();
    if (mode == QStringLiteral("qsel"))
        return runQsel();
    std::fprintf(stderr, "usage: fixes_probe timeout|seed|polish|export|settings|qsel\n");
    return 2;
}
