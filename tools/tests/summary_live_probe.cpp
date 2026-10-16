// 内容总结端到端探针（真实 GLM API）：
//   A) 并发闸：5 个 queueIfBusy 请求并发 → 观察排队（总耗时 ≳ 2× 单请求）且全部成功
//   B) 分块路径：10000 字符转录（>9000 阈值）→ map 多块 + 导读
//   C) 单次路径：2500 字符 → 单请求
#include "summarygenerator.h"
#include "llmutils.h"
#include "settingsdialog.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <cstdio>

static QElapsedTimer g_wall;

int main(int argc, char **argv)
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));

    if (AppSettings::llmApiKey().isEmpty()) {
        std::printf("SUMMARY_FAIL: no api key\n");
        return 1;
    }
    std::printf("key: configured\n");

    // ---- A) 并发闸排队 ----
    {
        std::printf("== A) 5 concurrent queueIfBusy ==\n");
        g_wall.start();
        int okCnt = 0;
        int failCnt = 0;
        QEventLoop loop;
        auto done1 = [&okCnt, &failCnt, &loop]() {
            if (okCnt + failCnt >= 5)
                loop.quit();
        };
        for (int i = 0; i < 5; ++i) {
            LlmUtils::ChatParams p;
            p.maxNewTokens = 20;
            p.queueIfBusy = true;
            LlmUtils::postChat(
                QStringLiteral("只回复一个数字：1"), p,
                [i, &okCnt, &done1](const QString &) {
                    std::printf("  req%d ok @%.1fs\n", i + 1, g_wall.elapsed() / 1000.0);
                    ++okCnt;
                    done1();
                },
                [i, &failCnt, &done1](const QString &e) {
                    std::printf("  req%d FAIL: %s\n", i + 1, e.toUtf8().constData());
                    ++failCnt;
                    done1();
                });
        }
        QTimer::singleShot(120000, &loop, &QEventLoop::quit);
        loop.exec();
        std::printf("  A: ok=%d fail=%d total=%.1fs\n", okCnt, failCnt,
                    g_wall.elapsed() / 1000.0);
    }

    // ---- B) 分块路径（400 条 × ~25 字 = 10000 字符）----
    {
        std::printf("== B) 10000 chars chunked ==\n");
        QVector<Subtitle::Cue> cues;
        for (int i = 0; i < 400; ++i)
            cues.append(Subtitle::Cue{
                qint64(i) * 4000, qint64(i) * 4000 + 3500,
                QStringLiteral("这一节我们讲解第%1个知识点，质心的计算方法与对称物体的特殊情况分析")
                    .arg(i)});
        SummaryGenerator gen;
        g_wall.start();
        QEventLoop loop;
        QObject::connect(&gen, &SummaryGenerator::stateChanged,
                         [](const QString &s) {
                             std::printf("  [state] %s\n", s.toUtf8().constData());
                         });
        QObject::connect(&gen, &SummaryGenerator::finished,
                         [&loop](const QString &, const QString &t) {
                             std::printf("  finished: %d chars, head: %s\n", t.size(),
                                         t.left(60).toUtf8().constData());
                             loop.quit();
                         });
        QObject::connect(&gen, &SummaryGenerator::failed,
                         [&loop](const QString &, const QString &e) {
                             std::printf("  FAILED: %s\n", e.toUtf8().constData());
                             loop.quit();
                         });
        gen.generateAsync(QStringLiteral("probe://chunk"), cues, {});
        QTimer::singleShot(240000, &loop, &QEventLoop::quit);
        loop.exec();
        std::printf("  B: %.1fs\n", g_wall.elapsed() / 1000.0);
    }

    // ---- C) 单次路径（100 条 ≈ 2500 字符）----
    {
        std::printf("== C) 2500 chars single ==\n");
        QVector<Subtitle::Cue> cues;
        for (int i = 0; i < 100; ++i)
            cues.append(Subtitle::Cue{
                qint64(i) * 4000, qint64(i) * 4000 + 3500,
                QStringLiteral("老师举例说明第%1类规则物体的质心求解步骤并演示对角线交点法").arg(i)});
        SummaryGenerator gen;
        g_wall.start();
        QEventLoop loop;
        QObject::connect(&gen, &SummaryGenerator::finished,
                         [&loop](const QString &, const QString &t) {
                             std::printf("  finished: %d chars\n", t.size());
                             loop.quit();
                         });
        QObject::connect(&gen, &SummaryGenerator::failed,
                         [&loop](const QString &, const QString &e) {
                             std::printf("  FAILED: %s\n", e.toUtf8().constData());
                             loop.quit();
                         });
        gen.generateAsync(QStringLiteral("probe://single"), cues, {});
        QTimer::singleShot(120000, &loop, &QEventLoop::quit);
        loop.exec();
        std::printf("  C: %.1fs\n", g_wall.elapsed() / 1000.0);
    }
    std::printf("SUMMARY_PROBE_DONE\n");
    return 0;
}
