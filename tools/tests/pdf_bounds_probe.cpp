// ===== P0a-1 bounds 对齐验证探针（离屏）=====
// 样本五类：单栏中文报告 / 双栏英文论文(含表格) / 横版幻灯 / 源码清单 / 合成扫描页。
// 逐页记录：text() 按 \n 切分行数 vs bounds().size()、差值、x 聚类间隙比（栏式判断）、
// y 逆序数（阅读顺序可行性）、文本层空页表现；坐标系核实 = bounds 极值 vs 页面点尺寸。
// 产出：Markdown 报告（路径由脚本传入）。只采数据不下结论——判读在人（用户定案纪律）。
#include <QGuiApplication>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QPdfWriter>
#include <QPainter>
#include <QImage>
#include <QPageSize>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QVector>
#include <algorithm>
#include <cstdio>

struct PageRec
{
    QString file;
    int page = 0;
    int textChars = 0;
    int textLines = 0;
    int boundsCount = 0;
    int diff = 0;
    qreal maxGapRatio = 0;
    QString layout;
    int yInversions = 0;
    QString note;
};

static QString layoutOf(int boundsCount, qreal maxGapRatio)
{
    if (boundsCount == 0)
        return QStringLiteral("无文本层");
    if (boundsCount < 6)
        return QStringLiteral("文本稀疏");
    if (maxGapRatio > 0.15)
        return QStringLiteral("双栏疑似");
    return QStringLiteral("单栏疑似");
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    // 参数：输出 md 路径 + 样本 PDF 列表
    const QString outPath = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();
    QStringList files;
    for (int i = 2; i < argc; ++i)
        files << QString::fromLocal8Bit(argv[i]);
    if (outPath.isEmpty() || files.isEmpty()) {
        std::printf("用法: pdf_bounds_probe <输出.md> <样本.pdf> [...]\n");
        return 2;
    }

    QString report;
    report += QStringLiteral("# P0a-1 bounds 对齐验证报告\n\n");
    report += QStringLiteral("## 样本清单\n\n");
    for (const QString &f : files) {
        QFileInfo fi(f);
        report += QStringLiteral("- %1（%2 KB）\n").arg(fi.fileName()).arg(fi.size() / 1024);
    }

    // ---- 合成扫描页：无文本层样本（渲染首份样本第 1 页 → 包成新 PDF）----
    {
        QPdfDocument src;
        if (src.load(files.first()) == QPdfDocument::Error::None) {
            const QString scanned = QFileInfo(files.first()).absolutePath()
                                    + QStringLiteral("/synthetic_scanned.pdf");
            const QImage img = src.render(0, QSize(1240, 1754));
            QPdfWriter w(scanned);
            w.setPageSize(QPageSize(QPageSize::A4));
            QPainter p(&w);
            p.drawImage(QRect(0, 0, w.width(), w.height()), img);
            p.end();
            files << scanned;
            report += QStringLiteral("- %1（合成扫描页：无文本层）\n").arg(QFileInfo(scanned).fileName());
        }
    }
    report += QStringLiteral("\n## 逐页数据\n\n");
    report += QStringLiteral("| 文件 | 页 | 文本字符 | \\n行数 | bounds数 | 差 | 间隙比 | 栏式 | y逆序 | 备注 |\n");
    report += QStringLiteral("|---|---|---|---|---|---|---|---|---|---|\n");

    // 坐标系核实：全部样本 bounds 极值 vs 各页页面点尺寸
    qreal globalMinX = 1e9, globalMinY = 1e9, globalMaxX = -1e9, globalMaxY = -1e9;
    qreal pageWMax = 0, pageHMax = 0;
    int alignOk = 0, alignBad = 0, emptyPages = 0, total = 0;

    for (const QString &f : files) {
        QPdfDocument doc;
        if (doc.load(f) != QPdfDocument::Error::None) {
            report += QStringLiteral("\n**无法加载：%1**\n").arg(QFileInfo(f).fileName());
            continue;
        }
        const int n = doc.pageCount();
        for (int pi = 0; pi < n; ++pi) {
            const QPdfSelection sel = doc.getAllText(pi);
            const QString text = sel.text();
            const QList<QPolygonF> bounds = sel.bounds();
            PageRec r;
            r.file = QFileInfo(f).fileName();
            r.page = pi + 1;
            r.textChars = text.size();
            for (const QString &l : text.split(QLatin1Char('\n')))
                if (!l.trimmed().isEmpty())
                    ++r.textLines;
            r.boundsCount = bounds.size();
            r.diff = r.textLines - r.boundsCount;
            if (text.trimmed().isEmpty()) {
                ++emptyPages;
                r.note = QStringLiteral("无文本层");
                ++total;
                report += QStringLiteral("| %1 | %2 | 0 | 0 | 0 | — | — | 无文本层 | — | %3 |\n")
                              .arg(r.file, QString::number(r.page), r.note);
                continue;
            }
            const QSizeF ps = doc.pagePointSize(pi);
            pageWMax = qMax(pageWMax, ps.width());
            pageHMax = qMax(pageHMax, ps.height());
            QVector<qreal> cx;
            for (const QPolygonF &poly : bounds) {
                const QRectF br = poly.boundingRect();
                cx << br.center().x();
                globalMinX = qMin(globalMinX, br.left());
                globalMinY = qMin(globalMinY, br.top());
                globalMaxX = qMax(globalMaxX, br.right());
                globalMaxY = qMax(globalMaxY, br.bottom());
            }
            std::sort(cx.begin(), cx.end());
            qreal maxGap = 0;
            for (int i = 1; i < cx.size(); ++i)
                maxGap = qMax(maxGap, cx[i] - cx[i - 1]);
            r.maxGapRatio = ps.width() > 0 ? maxGap / ps.width() : 0;
            r.layout = layoutOf(r.boundsCount, r.maxGapRatio);
            for (int i = 1; i < bounds.size(); ++i)
                if (bounds.at(i).boundingRect().top()
                    < bounds.at(i - 1).boundingRect().top() - 1.0)
                    ++r.yInversions;
            r.note = QStringLiteral("首框(%1,%2 %3x%4)")
                         .arg(QString::number(bounds.value(0).boundingRect().left(), 'f', 1),
                              QString::number(bounds.value(0).boundingRect().top(), 'f', 1),
                              QString::number(bounds.value(0).boundingRect().width(), 'f', 1),
                              QString::number(bounds.value(0).boundingRect().height(), 'f', 1));
            if (r.diff == 0)
                ++alignOk;
            else
                ++alignBad;
            ++total;
            report += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 | %9 | %10 |\n")
                          .arg(QFileInfo(f).fileName(), QString::number(r.page),
                               QString::number(r.textChars), QString::number(r.textLines),
                               QString::number(r.boundsCount), QString::number(r.diff),
                               QString::number(r.maxGapRatio, 'f', 2), r.layout,
                               QString::number(r.yInversions), r.note);
        }
    }

    // ---- 坐标系核实 ----
    report += QStringLiteral("\n## 坐标系核实\n\n");
    report += QStringLiteral(
                  "- bounds 极值：x [%1, %2]，y [%3, %4]\n"
                  "- 页面点尺寸最大：宽 %5 × 高 %6（单位=point，QPdfDocument::pagePointSize）\n"
                  "- 判读：极值落在 [0, 页面宽高] 内 → 坐标系为页面点坐标（原点左上）；"
                  "若显著超出 → 为其他 DPI 空间，高亮叠加前须换算\n")
                  .arg(QString::number(globalMinX, 'f', 1), QString::number(globalMaxX, 'f', 1),
                       QString::number(globalMinY, 'f', 1), QString::number(globalMaxY, 'f', 1),
                       QString::number(pageWMax, 'f', 1), QString::number(pageHMax, 'f', 1));

    // ---- 对齐统计 ----
    report += QStringLiteral("\n## 对齐统计\n\n");
    report += QStringLiteral("- 有文本层页数：%1；其中 \\n行数 == bounds数 的页：%2；不等的页：%3；"
                              "无文本层页：%4\n")
                  .arg(QString::number(total), QString::number(alignOk),
                       QString::number(alignBad), QString::number(emptyPages));
    report += QStringLiteral("\n（原始数据即上表——判读与 page_blocks 表结构由人工依据本报告定。）\n");

    QFile out(outPath);
    if (out.open(QIODevice::WriteOnly | QIODevice::Text)) {
        out.write(report.toUtf8());
        out.close();
        std::printf("报告已写入 %s\n", outPath.toLocal8Bit().constData());
    } else {
        std::printf("报告写入失败：%s\n（以下为报告全文）\n", outPath.toLocal8Bit().constData());
        std::printf("%s\n", report.toUtf8().constData());
    }
    return 0;
}
