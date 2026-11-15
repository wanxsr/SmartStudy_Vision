// ===== 文献管线入库探针（真实解析链路，与主程序同库）=====
// org/app=ZhiYing → PdfDocStore 写真实 history.db：三篇试验模板 PDF
//   → PdfParser（真实类，文本层+行框 buildPageBoxes）→ replacePages+replacePageBlocks
//   → 回环校验 pagesFor/hasBlocks/blocksFor/match_status 统计。
//   入库后 GUI 文献层即可见（用户"放进去"诉求）；扫描页 OCR 无 Key 时跳过（三篇均文本层）。
// 产出：docs/probes/lit_pipeline_report.md
#include <QGuiApplication>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QTimer>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QVector>

#include "pdfparser.h"
#include "pdfdocstore.h"

#include <cstdio>

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    // 与主程序同源配置与数据库：入库即真实可见（这是"放进去"的本意，非隔离沙盒）
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));

    const QString dir = QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/samples/templates");
    QStringList files = {
        QDir(dir).filePath(QStringLiteral("Attention Is All You Need (1706.03762).pdf")),
        QDir(dir).filePath(QStringLiteral("BERT Pre-training (1810.04805).pdf")),
        QDir(dir).filePath(QStringLiteral("Generative Adversarial Networks (1406.2661).pdf")),
    };

    QString report;
    report += QStringLiteral("# 三篇试验论文入库实测（真实解析链路，2026-11-15）\n\n");
    report += QStringLiteral("> 链路：PdfParser 文本层逐页抽取 + 行框几何（getSelectionAtIndex 回环+视觉行分组）"
                             " → replacePages+replacePageBlocks 真实落 history.db（org=ZhiYing，GUI 文献层可见）\n\n");

    PdfParser parser;
    QVector<QPair<QString, QPair<QVector<PdfPageText>, QVector<PdfBox>>>> done;
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    guard.start(600000);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    bool failed = false;
    QString failReason;
    QObject::connect(&parser, &PdfParser::finished, &loop,
                     [&](const QString &path, const QVector<PdfPageText> &pages,
                         const QVector<PdfBox> &boxes) {
                         done.append({ path, { pages, boxes } });
                         loop.quit(); // 串行：一篇完成再派下一篇
                     });
    QObject::connect(&parser, &PdfParser::failed, &loop,
                     [&](const QString &, const QString &reason) {
                         failed = true;
                         failReason = reason;
                         loop.quit();
                     });

    QElapsedTimer tm;
    tm.start();
    for (const QString &f : files) {
        if (!QFileInfo(f).exists()) {
            std::printf("缺样本：%s\n", f.toLocal8Bit().constData());
            return 2;
        }
        parser.startAsync(f);
        loop.exec();
        if (failed) {
            std::printf("解析失败：%s\n", failReason.toUtf8().constData());
            return 1;
        }
    }
    const qint64 parseMs = tm.elapsed();

    // ---- 落库回环校验（读的就是真实 history.db）----
    report += QStringLiteral("| 论文 | 页数 | 有文字页 | 行框数 | matched占比 | 库回环 |\n|---|---|---|---|---|---|\n");
    int totalBoxes = 0, totalMatched = 0;
    for (const auto &d : done) {
        const QString &path = d.first;
        const auto &pages = d.second.first;
        const auto &boxes = d.second.second;
        // 真实入库（与 TaskManager::beginParsePdf 收尾同款两连写）
        const QFileInfo fi(path);
        const bool wrote = PdfDocStore::instance().replacePages(
                               path, fi.size(), fi.lastModified().toMSecsSinceEpoch(), pages)
                           && PdfDocStore::instance().replacePageBlocks(
                               path, fi.size(), fi.lastModified().toMSecsSinceEpoch(), boxes);
        const int textPages = [&] {
            int n = 0;
            for (const auto &p : pages)
                if (!p.text.trimmed().isEmpty())
                    ++n;
            return n;
        }();
        int matched = 0;
        for (const auto &b : boxes)
            if (b.matchStatus == QStringLiteral("matched"))
                ++matched;
        totalBoxes += boxes.size();
        totalMatched += matched;
        // 回环：重读库校验数量一致
        const QVector<PdfBox> rt = PdfDocStore::instance().blocksFor(path);
        const bool roundTrip = wrote && rt.size() == boxes.size()
                               && PdfDocStore::instance().hasFreshParse(path)
                               && PdfDocStore::instance().hasBlocks(path);
        report += QStringLiteral("| %1 | %2 | %3 | %4 | %5% | %6 |\n")
                      .arg(QFileInfo(path).completeBaseName())
                      .arg(pages.size())
                      .arg(textPages)
                      .arg(boxes.size())
                      .arg(boxes.isEmpty()
                               ? QStringLiteral("0")
                               : QString::number(100.0 * matched / boxes.size(), 'f', 1))
                      .arg(roundTrip ? QStringLiteral("✅") : QStringLiteral("❌"));
    }
    report += QStringLiteral(
                  "\n## 汇总\n\n- 三篇总行框：%1，matched %2（%3%）——与 P0a 探针口径一致\n"
                  "- 解析+落库总耗时 %4ms（含 QtConcurrent 派发）\n"
                  "- 库：history.db（org=ZhiYing）——GUI 文献层刷新即见三篇\n")
                  .arg(totalBoxes)
                  .arg(totalMatched)
                  .arg(totalBoxes ? QString::number(100.0 * totalMatched / totalBoxes, 'f', 1)
                                  : QStringLiteral("0"))
                  .arg(parseMs);
    QFile rf(QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/lit_pipeline_report.md"));
    if (rf.open(QIODevice::WriteOnly | QIODevice::Text))
        rf.write(report.toUtf8());
    std::printf("%s", report.toUtf8().constData());
    return 0;
}
