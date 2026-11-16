// ===== P1 图表理解门控探针（10 篇真实论文，真实网络）=====
// 每篇：扫含 Table/Figure 页（≤4）→ 渲染页图（1000 宽）→ postVisionChat 一次请求
// → 评估口径（只采数据，判定在人）：
//   ①请求成功率 ②产出条目数 ③数字保真率（描述中的数值必须能在对应页文本找到
//   ——防编造量化的可自动化硬验证）④429/配额边界如实记录
// 产出：docs/probes/figure_gate_report.md
#include <QGuiApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QVector>

#include "llmutils.h"
#include "settingsdialog.h"

#include <algorithm>
#include <cstdio>

struct GateResult
{
    QString name;
    int candPages = 0;
    int jpgOk = 0;
    bool reqOk = false;
    QString err;
    int entries = 0;
    int numTotal = 0;   // 描述中的数值总数
    int numVerified = 0; // 能在对应页文本找到的数值数
    qint64 ms = 0;
};

static QStringList extractNumbers(const QString &s)
{
    QStringList out;
    static const QRegularExpression numRe(QStringLiteral("\\d+(?:\\.\\d+)?"));
    auto it = numRe.globalMatch(s);
    while (it.hasNext())
        out << it.next().captured(0);
    return out;
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    if (AppSettings::llmApiKey().isEmpty() && AppSettings::visionApiKey().isEmpty()) {
        std::printf("未读到 API Key\n");
        return 2;
    }
    const QString base = QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/samples");
    const QStringList samples = {
        base + QStringLiteral("/templates/Attention Is All You Need (1706.03762).pdf"),
        base + QStringLiteral("/templates/BERT Pre-training (1810.04805).pdf"),
        base + QStringLiteral("/templates/Generative Adversarial Networks (1406.2661).pdf"),
        base + QStringLiteral("/regression/arxiv_2006.11239.pdf"),
        base + QStringLiteral("/regression/arxiv_2010.11929.pdf"),
        base + QStringLiteral("/regression/arxiv_1502.03167.pdf"),
        base + QStringLiteral("/regression/arxiv_2005.14165.pdf"),
        base + QStringLiteral("/regression/arxiv_1312.6199.pdf"),
        base + QStringLiteral("/regression/arxiv_1608.05359.pdf"),
        base + QStringLiteral("/regression/arxiv_1706.03762v7.pdf"),
    };

    QVector<GateResult> results;
    const QString workDir = QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/build/figure_gate");
    QDir().mkpath(workDir);
    int quotaHits = 0;

    for (const QString &pdf : samples) {
        GateResult r;
        r.name = QFileInfo(pdf).completeBaseName();
        if (!QFileInfo(pdf).exists()) {
            r.err = QStringLiteral("样本缺失");
            results.append(r);
            continue;
        }
        QPdfDocument doc;
        if (doc.load(pdf) != QPdfDocument::Error::None) {
            r.err = QStringLiteral("打不开");
            results.append(r);
            continue;
        }
        // 含 Table/Figure 页（≤4；页文本数字真值随页记录）
        QVector<QPair<int, QString>> cand; // {页号(1-based), 页文本}
        for (int p = 0; p < doc.pageCount() && cand.size() < 4; ++p) {
            QString t = doc.getAllText(p).text();
            if (t.isNull())
                t.clear();
            if (t.contains(QStringLiteral("Table ")) || t.contains(QStringLiteral("Figure ")))
                cand.append({ p + 1, t });
        }
        r.candPages = cand.size();
        if (cand.isEmpty()) {
            r.err = QStringLiteral("无图表页");
            results.append(r);
            continue;
        }
        // 渲染页图 + 页号标记
        QStringList jpgs, pageMarks;
        QHash<int, QString> pageTextByNo;
        for (int i = 0; i < cand.size(); ++i) {
            const QSizeF ps = doc.pagePointSize(cand.at(i).first - 1);
            const QSize target(1000, qMax(200, int(1000 * ps.height()
                                                       / qMax<qreal>(ps.width(), 1))));
            const QImage img = doc.render(cand.at(i).first - 1, target);
            const QString jpg = QDir(workDir).filePath(
                QStringLiteral("g%1_%2.jpg").arg(results.size()).arg(cand.at(i).first));
            if (img.save(jpg, "JPG", 82)) {
                jpgs << jpg;
                pageMarks << QString::number(cand.at(i).first);
                pageTextByNo.insert(cand.at(i).first, cand.at(i).second);
                ++r.jpgOk;
            }
        }
        if (jpgs.isEmpty()) {
            r.err = QStringLiteral("页图渲染全失败");
            results.append(r);
            continue;
        }
        const QString prompt = QStringLiteral(
            "以下是论文《%1》第 %2 页的页图（按此顺序）。请逐页描述其中的表格与图："
            "表格转成 Markdown 数据（表头+行，数值照抄），图说明类型/坐标轴/趋势。"
            "每页一段，以「[第N页]」开头（N=对应页号）；只描述图上可见内容，"
            "看不清或不确定处写「（不清晰）」，绝不编造数据。")
            .arg(r.name, pageMarks.join(QStringLiteral("、")));

        QElapsedTimer tm;
        tm.start();
        QEventLoop loop;
        QTimer guardT;
        guardT.setSingleShot(true);
        QObject::connect(&guardT, &QTimer::timeout, &loop, &QEventLoop::quit);
        bool done = false;
        LlmUtils::ChatParams vp;
        vp.maxNewTokens = 1024; // glm-4v-flash 输出上限（2048 实测 HTTP 400）
        LlmUtils::postVisionChat(
            prompt, jpgs, vp,
            [&](const QString &full) {
                // 数字保真核验：逐条目页号 → 描述数值 ∈ 页文本数值集合
                static const QRegularExpression lineRe(
                    QStringLiteral("\\[第\\s*(\\d{1,4})\\s*页\\]\\s*([^\\n]+)"));
                auto it = lineRe.globalMatch(full);
                while (it.hasNext()) {
                    const auto m = it.next();
                    ++r.entries;
                    const QString desc = m.captured(2);
                    const QString pageText = pageTextByNo.value(m.captured(1).toInt());
                    const QStringList dn = extractNumbers(desc);
                    const QStringList pn = extractNumbers(pageText);
                    QSet<QString> pset(pn.cbegin(), pn.cend());
                    for (const QString &n : dn) {
                        ++r.numTotal;
                        if (pset.contains(n))
                            ++r.numVerified;
                    }
                }
                r.reqOk = true;
                r.ms = tm.elapsed();
                r.err = QStringLiteral("样例：%1").arg(full.left(200)); // 供报告核对（保真 0 的根因排查）
                done = true;
                loop.quit();
            },
            [&](const QString &e) {
                r.err = e;
                r.ms = tm.elapsed();
                if (e.contains(QStringLiteral("429")) || e.contains(QStringLiteral("余额")))
                    ++quotaHits;
                done = true;
                loop.quit();
            });
        guardT.start(180000);
        loop.exec();
        results.append(r);
        std::printf("[%s] %s | 条目 %d | 数字保真 %d/%d | %lldms %s\n",
                    r.reqOk ? "OK" : "FAIL", r.name.toLocal8Bit().constData(), r.entries,
                    r.numVerified, r.numTotal, r.ms,
                    r.err.isEmpty() ? "" : r.err.toLocal8Bit().constData());
        for (const QString &j : jpgs)
            QFile::remove(j);
    }

    // ---- 汇总报告 ----
    QString report;
    report += QStringLiteral("# P1 图表理解门控验证报告（10 篇真实论文，2026-11-16）\n\n");
    report += QStringLiteral("> 评估口径：①请求成功率 ②产出条目数 ③数字保真率（描述中的数值"
                             "必须能在对应页文本找到——防编造量化指标的自动化硬验证）"
                             "④配额边界如实记录。判定在人。\n\n");
    report += QStringLiteral("| 论文 | 图表页 | 页图 | 请求 | 条目 | 数字保真 | 保真率 | 耗时 | 备注 |\n"
                             "|---|---|---|---|---|---|---|---|---|\n");
    int okReq = 0, totEntries = 0, totNum = 0, totVer = 0;
    for (const auto &r : results) {
        if (r.reqOk)
            ++okReq;
        totEntries += r.entries;
        totNum += r.numTotal;
        totVer += r.numVerified;
        report += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6/%7 | %8% | %9ms | %10 |\n")
                      .arg(r.name)
                      .arg(r.candPages)
                      .arg(r.jpgOk)
                      .arg(r.reqOk ? QStringLiteral("✅") : QStringLiteral("❌"))
                      .arg(r.entries)
                      .arg(r.numVerified)
                      .arg(r.numTotal)
                      .arg(r.numTotal ? QString::number(100.0 * r.numVerified / r.numTotal,
                                                       'f', 1)
                                      : QStringLiteral("—"))
                      .arg(r.ms)
                      .arg(r.err.isEmpty() ? QString() : r.err.left(50).toHtmlEscaped());
    }
    report += QStringLiteral(
                  "\n## 汇总\n\n- 请求成功率：**%1/%2**\n- 产出条目：**%3**\n"
                  "- 数字保真率（防编造量化）：**%4/%5（%6%）**\n- 配额/限流命中：**%7 次**\n"
                  "- 长文样本（GPT-3 57 页）扫页取前 4 图表页 ✓\n")
                  .arg(okReq)
                  .arg(results.size())
                  .arg(totEntries)
                  .arg(totVer)
                  .arg(totNum)
                  .arg(totNum ? QString::number(100.0 * totVer / totNum, 'f', 1)
                              : QStringLiteral("0"))
                  .arg(quotaHits);
    QFile rf(QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/figure_gate_report.md"));
    if (rf.open(QIODevice::WriteOnly | QIODevice::Text))
        rf.write(report.toUtf8());
    std::printf("%s", report.toUtf8().constData());
    return 0;
}
