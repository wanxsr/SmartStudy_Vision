// ===== 绘图通道端到端探针（真实网络 + 主程序真实 Key + 便携 Python）=====
// 链路：Attention 论文 Table 2 页材料 → postChat 生成 matplotlib 脚本
//      （与 dispatchPaperPlot 同提示词口径）→ 提取代码块 → PlotRunner 便携 Python 执行
//      → plot_output.png 就位判定。产出 docs/probes/plot_e2e_report.md + 成图。
#include <QGuiApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QTimer>
#include <QVector>

#include "llmutils.h"
#include "plotrunner.h"
#include "settingsdialog.h"

#include <cstdio>

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    if (AppSettings::llmApiKey().isEmpty()) {
        std::printf("未读到在线 API Key\n");
        return 2;
    }
    if (!PlotRunner::available()) {
        std::printf("%s\n", PlotRunner::unavailableHint().toLocal8Bit().constData());
        return 2;
    }
    const QString pdf = QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/samples/attention_1706.03762.pdf");
    QPdfDocument doc;
    if (doc.load(pdf) != QPdfDocument::Error::None) {
        std::printf("样本打不开\n");
        return 1;
    }
    // Table 2 所在页（第 8 页附近，找含 "Table 2" 的页）
    QString material;
    for (int i = 0; i < doc.pageCount(); ++i) {
        QString t = doc.getAllText(i).text();
        if (t.isNull())
            t.clear();
        if (t.contains(QStringLiteral("Table 2"))) {
            material = QStringLiteral("[第%1页]\n%2").arg(i + 1).arg(t.trimmed());
            break;
        }
    }
    if (material.isEmpty()) {
        std::printf("未找到 Table 2 页\n");
        return 1;
    }

    const QString prompt = QStringLiteral(
        "你是学术绘图助手。以下是文献《Attention Is All You Need》的页材料。"
        "请生成**一个完整可独立运行**的 Python matplotlib 脚本：把 Table 2 中"
        " Transformer (base) 与 Transformer (big) 在 EN-DE 与 EN-FR 的 BLEU 画成分组柱状图。\n"
        "硬性要求：\n"
        "1. 开头：import matplotlib; matplotlib.use(\"Agg\")；\n"
        "2. 数据必须硬编码自材料（Table 2 的 BLEU 数值照抄）；\n"
        "3. 结尾必须：fig.savefig(os.path.join(os.path.dirname(os.path.abspath(__file__)), \"plot_output.png\"), dpi=150, bbox_inches=\"tight\")；\n"
        "4. 禁止 plt.show()；图表有标题与轴标签；\n"
        "5. 只输出一个 ```python 代码块。\n\n%1").arg(material);

    QElapsedTimer tm;
    tm.start();
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    QString scriptOut, errOut;
    bool okGen = false;
    LlmUtils::postChat(
        prompt, LlmUtils::ChatParams(),
        [&](const QString &full) { scriptOut = full; okGen = true; loop.quit(); },
        [&](const QString &err) { errOut = err; loop.quit(); });
    guard.start(120000);
    loop.exec();
    if (!okGen) {
        std::printf("脚本生成失败：%s\n", errOut.toUtf8().constData());
        return 1;
    }
    const qint64 genMs = tm.elapsed();

    static const QRegularExpression blockRe(
        QStringLiteral("```(?:python|py)?\\s*\\n([\\s\\S]*?)```"));
    const auto m = blockRe.match(scriptOut);
    QString script = m.hasMatch() ? m.captured(1) : scriptOut;
    const bool hasSavefig = script.contains(QStringLiteral("savefig"));

    const QString workDir = QDir(QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes"))
                                 .filePath(QStringLiteral("plot_e2e_work"));
    QDir().mkpath(workDir);
    const QString scriptPath = QDir(workDir).filePath(QStringLiteral("plot.py"));
    QFile f(scriptPath);
    f.open(QIODevice::WriteOnly | QIODevice::Truncate);
    f.write(script.toUtf8());
    f.close();

    QElapsedTimer tm2;
    tm2.start();
    QEventLoop loop2;
    QTimer guard2;
    guard2.setSingleShot(true);
    QObject::connect(&guard2, &QTimer::timeout, &loop2, &QEventLoop::quit);
    bool okRun = false, doneRun = false;
    QString runErr;
    PlotRunner runner;
    QObject::connect(&runner, &PlotRunner::finished, &loop2,
                     [&](const QString &, bool ok, const QString &err) {
                         okRun = ok;
                         runErr = err;
                         doneRun = true;
                         loop2.quit();
                     });
    runner.runScriptAsync(scriptPath);
    guard2.start(120000);
    loop2.exec();
    const qint64 runMs = tm2.elapsed();
    const QString img = PlotRunner::outputImageFor(scriptPath);

    QString report;
    report += QStringLiteral("# 绘图通道端到端报告（缺口1·代码与绘图脚本生成，2026-11-14）\n\n");
    report += QStringLiteral(
                  "| 环节 | 结果 | 耗时 |\n|---|---|---|\n"
                  "| 脚本生成（云端 glm-4-flash） | %1 | %2ms |\n"
                  "| 脚本含 savefig 约定 | %3 | — |\n"
                  "| 便携 Python 执行 | %4 | %5ms |\n"
                  "| 成图 plot_output.png 就位 | %6 | — |\n\n")
                  .arg(okGen ? QStringLiteral("✅")
                             : QStringLiteral("❌ ") + errOut.left(80))
                  .arg(genMs)
                  .arg(hasSavefig ? QStringLiteral("✅") : QStringLiteral("❌"))
                  .arg(okRun ? QStringLiteral("✅")
                             : QStringLiteral("❌ ") + runErr.left(120))
                  .arg(runMs)
                  .arg(img.isEmpty() ? QStringLiteral("❌") : QStringLiteral("✅ ") + img);
    report += QStringLiteral("\n（端到端链路=意图→材料→脚本→执行→产物，全部离线可复现："
                             "脚本落盘 docs/probes/plot_e2e_work/plot.py，重跑同图。）\n");
    QFile rf(QStringLiteral("D:/Project/qt-project/Knowledge_Mapping/docs/probes/plot_e2e_report.md"));
    if (rf.open(QIODevice::WriteOnly | QIODevice::Text))
        rf.write(report.toUtf8());
    std::printf("%s", report.toUtf8().constData());
    return (okGen && hasSavefig && okRun && !img.isEmpty()) ? 0 : 1;
}
