// ===== 缺口4·扫描件 OCR 实测探针（真实网络 + 主程序真实 Key）=====
// 造"有真值"的扫描件：QPainter 把已知中英文文本行画成页图 → 包成 PDF（无文本层，
// 视觉 OCR 才会兜底）。真值 = 画上去的文本数组；OCR 走 PdfOcr 真链路 → 逐页算
// 字符命中率（归一化空白后的子串命中率 + 编辑距离比），出准确率报告。
// 判读纪律：只采数据（可用率/准确率/耗时），判定在人。
#include <QGuiApplication>
#include <QFontDatabase>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QPainter>
#include <QPageSize>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QTextStream>
#include <QTimer>
#include <QVector>

#include "pdfocr.h"
#include "llmutils.h"
#include "settingsdialog.h"

#include <algorithm>
#include <cstdio>

namespace {

// 每页真值：标题 + 若干正文行（中英文混合；字数已知可算命中）
struct GroundTruth
{
    QString title;
    QStringList lines;
};

QString normalizeWs(const QString &s)
{
    QString out = s;
    out.remove(QRegularExpression(QStringLiteral("\\s+")));
    return out;
}

// 归一化后的字符命中率：真值行在 OCR 页文本中的最长公共连续覆盖（简化为
// "真值行作为子串出现次数" + 未命中行的最长公共子串比例），双指标如实记录
int lcsLen(const QString &a, const QString &b)
{
    if (a.isEmpty() || b.isEmpty())
        return 0;
    int best = 0;
    QVector<int> prev(b.size() + 1, 0), cur(b.size() + 1, 0);
    for (int i = 1; i <= a.size(); ++i) {
        for (int j = 1; j <= b.size(); ++j) {
            cur[j] = (a[i - 1] == b[j - 1]) ? prev[j - 1] + 1 : qMax(prev[j], cur[j - 1]);
            best = qMax(best, cur[j]);
        }
        prev = cur;
        std::fill(cur.begin(), cur.end(), 0);
    }
    return best;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    // offscreen 平台无系统字体目录（QFontDatabase 警告+画字空白）→ 注册内置 Noto 供合成页绘制
    const int fontId = QFontDatabase::addApplicationFont(
        QStringLiteral("D:/Project/qt-project/Knowledge_Mapping/tools/fonts/NotoSansCJKsc-Regular.otf"));
    const QString paintFamily = fontId < 0 ? QStringLiteral("Arial")
                                           : QFontDatabase::applicationFontFamilies(fontId).at(0);
    if (AppSettings::visionApiKey().isEmpty() && AppSettings::llmApiKey().isEmpty()) {
        std::printf("未读到视觉/在线 API Key（ZhiYing 主程序配置）\n");
        return 2;
    }

    // ---- 造扫描件：3 页 × 已知文本（画成 1240×1754 图 → QPdfWriter 包 PDF）----
    const QString outDir =
        QStringLiteral("D:/Project/qt-project/Knowledge_Mapping/docs/probes");
    const QString pdfPath = outDir + QStringLiteral("/synthetic_ocr_gt.pdf");
    QVector<GroundTruth> truth;
    {
        GroundTruth p1;
        p1.title = QStringLiteral("扫描件识别真值测试（第一页）");
        p1.lines = {
            QStringLiteral("知识图谱用图结构表示知识，节点代表实体，边代表关系。"),
            QStringLiteral("The Transformer architecture removes recurrence entirely."),
            QStringLiteral("学习二叉树的遍历之前，需要先理解栈与递归的概念。"),
            QStringLiteral("Self-attention computes pairwise similarity in O(n squared)."),
        };
        GroundTruth p2;
        p2.title = QStringLiteral("扫描件识别真值测试（第二页）");
        p2.lines = {
            QStringLiteral("Table 1: BLEU scores on the WMT 2014 test set."),
            QStringLiteral("Transformer (big) achieves 28.4 BLEU on EN-DE."),
            QStringLiteral("哈希表的时间复杂度平均为 O(1)，最坏为 O(n)。"),
        };
        GroundTruth p3;
        p3.title = QStringLiteral("扫描件识别真值测试（第三页）");
        p3.lines = {
            QStringLiteral("结论：该方法在小样本场景下表现稳定。"),
            QStringLiteral("We observe consistent gains across all benchmarks."),
        };
        truth << p1 << p2 << p3;

        QPdfWriter w(pdfPath);
        w.setPageSize(QPageSize(QPageSize::A4));
        w.setResolution(150);
        // newPage 必须在 painter 活跃期间调用（end 后调用无效 → 三页叠画一页：
        // 2026-11-14 探针抓到，PDF 实际 1 页、内容=最后一次画的第三页）
        QPainter wp(&w);
        for (int gi = 0; gi < truth.size(); ++gi) {
            const GroundTruth &g = truth[gi];
            QImage img(1240, 1754, QImage::Format_RGB32);
            img.fill(QColor(245, 245, 240));
            QPainter p(&img);
            p.setPen(QColor(25, 25, 25));
            QFont f(paintFamily);
            f.setPixelSize(40);
            p.setFont(f);
            int y = 140;
            p.drawText(QRect(100, y, 1040, 80), Qt::AlignLeft, g.title);
            y += 110;
            f.setPixelSize(30);
            p.setFont(f);
            for (const QString &line : g.lines) {
                p.drawText(QRect(100, y, 1040, 60), Qt::AlignLeft, line);
                y += 90;
            }
            p.end();
            wp.drawImage(QRect(0, 0, w.width(), w.height()), img);
            if (gi < truth.size() - 1)
                w.newPage();
        }
        wp.end();
    }
    std::printf("合成扫描件：%s（3 页，真值行 %d 条）\n", qPrintable(pdfPath),
                [&] { int n = 0; for (const auto &g : truth) n += g.lines.size(); return n; }());

    // ---- OCR 真链路（PdfOcr：页图 → glm-4v-flash 逐页串行）----
    // Page = {页号, 页图 jpg 绝对路径}——按 pdfparser 同口径渲染页图（1000 宽）
    PdfOcr ocr;
    if (!ocr.available()) {
        std::printf("PdfOcr 不可用（未配 Key）\n");
        return 2;
    }
    QVector<PdfOcr::Page> jobs;
    {
        QPdfDocument doc;
        if (doc.load(pdfPath) != QPdfDocument::Error::None) {
            std::printf("合成 PDF 回读失败\n");
            return 1;
        }
        for (int i = 0; i < doc.pageCount(); ++i) {
            const QSizeF ps = doc.pagePointSize(i);
            const QSize target(1000, qMax(200, int(1000 * ps.height() / qMax<qreal>(ps.width(), 1))));
            const QImage img = doc.render(i, target);
            const QString jpg = QDir(outDir).filePath(QStringLiteral("_ocr_gt_page_%1.jpg").arg(i + 1));
            img.save(jpg, "JPG", 82);
            jobs.append({ i + 1, jpg });
        }
    }
    QElapsedTimer tm;
    tm.start();
    // 单页逐页直发 postVisionChat（绕开 PdfOcr 批量/行号映射层，直测最底层"图→文字"；
    // 若单页全零命中=图片通道/模型问题，单页命中=批量层 bug——诊断口径分离）
    QHash<int, QString> byPageDirect;
    qint64 visMs = 0;
    for (const PdfOcr::Page &job : jobs) {
        QEventLoop pageLoop;
        QTimer pageGuard;
        pageGuard.setSingleShot(true);
        QObject::connect(&pageGuard, &QTimer::timeout, &pageLoop, &QEventLoop::quit);
        QElapsedTimer pageTm;
        pageTm.start();
        LlmUtils::ChatParams vp;
        vp.maxNewTokens = 1024;
        vp.temperature = 0.1;
        QString got;
        LlmUtils::postVisionChat(
            QStringLiteral("请逐字提取这张文档页图片上的全部文字（标题/正文），"
                           "保持原有行序输出，不要任何解释。"),
            { job.second }, vp,
            [&](const QString &full) { got = full; pageLoop.quit(); },
            [&](const QString &err) {
                got = QStringLiteral("[失败] %1").arg(err);
                pageLoop.quit();
            });
        pageGuard.start(120000);
        pageLoop.exec();
        visMs += pageTm.elapsed();
        byPageDirect.insert(job.first, got);
    }
    const qint64 totalMs = tm.elapsed();
    std::printf("单页直发 OCR 完成：%d 页，总耗时 %lldms（视觉 %lldms）\n",
                jobs.size(), totalMs, visMs);

    // ---- 逐页准确率 ----
    QString report;
    report += QStringLiteral("# 扫描件 OCR 实测报告（缺口4·输入素材可审查，2026-11-14）\n\n");
    report += QStringLiteral("> 合成扫描件：3 页已知真值文本（Noto 30~40px 渲染成图，无文本层）｜"
                             "视觉模型：%1 ｜总耗时 %2ms\n\n")
                  .arg(AppSettings::llmApiVisionModel().isEmpty()
                           ? QStringLiteral("glm-4v-flash")
                           : AppSettings::llmApiVisionModel())
                  .arg(totalMs);
    report += QStringLiteral("| 页 | 真值行 | 命中 | 行级命中率 | 平均行覆盖(LCS比) | 备注 |\n"
                             "|---|---|---|---|---|---|\n");
    const QHash<int, QString> &byPage = byPageDirect; // 单页直发结果
    int okPages = 0;
    for (int i = 0; i < truth.size(); ++i) {
        const QString raw = byPage.value(i + 1);
        if (!raw.isEmpty() && !raw.startsWith(QStringLiteral("[失败]")))
            ++okPages;
    }
    int gtLines = 0, hitLines = 0;
    double covSum = 0;
    int covN = 0;
    for (int i = 0; i < truth.size(); ++i) {
        const QString ocrText = normalizeWs(byPage.value(i + 1));
        int hit = 0;
        double cov = 0;
        int n = 0;
        for (const QString &line : truth[i].lines) {
            ++gtLines;
            ++n;
            const QString nl = normalizeWs(line);
            const bool contains = ocrText.contains(nl, Qt::CaseInsensitive);
            if (contains)
                ++hit;
            const int l = lcsLen(nl.toLower(), ocrText.toLower());
            cov += nl.isEmpty() ? 0 : qMin(1.0, qreal(l) / nl.size());
        }
        hitLines += hit;
        covSum += cov;
        covN += n;
        report += QStringLiteral("| %1 | %2 | %3 | %4% | %5% | %6 |\n")
                      .arg(i + 1)
                      .arg(n)
                      .arg(hit)
                      .arg(n ? QString::number(100.0 * hit / n, 'f', 0) : QStringLiteral("0"))
                      .arg(n ? QString::number(100.0 * cov / n, 'f', 1) : QStringLiteral("0"))
                      .arg(byPage.value(i + 1).isEmpty() ? QStringLiteral("OCR 无结果")
                                                         : QStringLiteral("OK"));
    }
    // 诊断段：模型实际返回的原文（判读 0 命中的根因必须看到原始输出）
    for (int i = 0; i < truth.size(); ++i) {
        const QString raw = byPage.value(i + 1);
        report += QStringLiteral("<!-- OCR原文 页%1: %2 -->\n")
                      .arg(i + 1)
                      .arg(raw.left(300).toHtmlEscaped());
        std::printf("页%d OCR 原文（前120字）：%s\n", i + 1,
                    raw.left(120).toUtf8().constData());
    }
    report += QStringLiteral(
                  "\n## 汇总\n\n- 行级命中率：**%1/%2（%3%）**——OCR 页文本逐字包含真值行\n"
                  "- 平均行覆盖（LCS/真值行长）：**%4%**——未整行命中时的部分还原度\n"
                  "- 页可用率：%5/%6\n")
                  .arg(hitLines)
                  .arg(gtLines)
                  .arg(gtLines ? QString::number(100.0 * hitLines / gtLines, 'f', 1)
                               : QStringLiteral("0"))
                  .arg(covN ? QString::number(100.0 * covSum / covN, 'f', 1) : QStringLiteral("0"))
                  .arg(okPages)
                  .arg(truth.size());
    report += QStringLiteral(
        "\n（判读在人：命中/覆盖数据只作「扫描件可审查」的证据；溯源层级限制如实记录——"
        "扫描页 OCR 文本无几何信息，page_blocks 落 scan_empty，行级锚点不可用。）\n");
    QFile rf(outDir + QStringLiteral("/scan_ocr_report.md"));
    if (rf.open(QIODevice::WriteOnly | QIODevice::Text))
        rf.write(report.toUtf8());
    std::printf("报告：docs/probes/scan_ocr_report.md\n");
    return 0;
}
