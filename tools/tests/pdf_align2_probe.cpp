// ===== P0a-1v2 行框配对验证探针（离屏）=====
// 验证 page_blocks 拟定主路径（用户 2026-11-13 定案口径）：
//   text() 按 \n 切行（字符区间已知）→ 逐行 getSelectionAtIndex(page, start, len)
//   取 selection → text() 回环比对（exact/trim/不一致 三档）+ bounds() 多边形，
//   多边形经 PageLines::assignVisualRows（与落库共用头）分视觉行号 line_no。
// 逐类页统计：回环配对率 / 零多边形行 / 跨行框 / 多边形形态 / 每页开销，
// 产出 docs/probes/p0a_align2_report.md。判读纪律：对齐不过不建表——本探针
// PASS 是 page_blocks DDL 落库的前置门；只采数据，判读核对表留人。
#include <QGuiApplication>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QPdfWriter>
#include <QPainter>
#include <QImage>
#include <QPageSize>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QTextStream>
#include <QVector>
#include <algorithm>
#include <cstdio>

#include "pagelinegroup.h"

struct PageStat
{
    QString file;
    int page = 0;
    int chars = 0;
    int lines = 0;       // \n 切分总行数（含空行）
    int nonEmpty = 0;    // 非空行（配对统计基数）
    int exactMatch = 0;  // 回环 == 原行
    int trimMatch = 0;   // 仅 trim 后相等
    int textDiff = 0;    // trim 后仍不一致（降级 unmatched 的候选）
    int zeroPoly = 0;    // 行有文字但 selection 无多边形
    int polyTotal = 0;   // 全页行 selection 多边形总数（= 落库框数）
    int gaPoly = 0;      // getAllText().bounds().size()（对照：run 级碎片数）
    int visRows = 0;     // 视觉行数
    qreal boxesPerRow = 0;
    int multiBandLines = 0; // 同一行文本的框跨多个视觉行（分组异常信号）
    qreal lineCostMs = 0;   // 逐行 getSelectionAtIndex 总耗时
    qreal gaCostMs = 0;     // getAllText 耗时
    QString tag;            // 表/图页 或 正文
    QString note;
};

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const QString outPath = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();
    QStringList files;
    for (int i = 2; i < argc; ++i)
        files << QString::fromLocal8Bit(argv[i]);
    if (outPath.isEmpty() || files.isEmpty()) {
        std::printf("用法: pdf_align2_probe <输出.md> <样本.pdf> [...]\n");
        return 2;
    }

    QString report;
    report += QStringLiteral("# P0a-1v2 行框配对验证报告\n\n");
    report += QStringLiteral("主路径：\\n 行区间 → getSelectionAtIndex 逐行取框 → 回环比对 → "
                             "assignVisualRows 分视觉行号。样本：\n\n");
    for (const QString &f : files)
        report += QStringLiteral("- %1（%2 KB）\n").arg(QFileInfo(f).fileName()).arg(f.size() / 1024);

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
            if (!files.contains(scanned))
                files << scanned;
            report += QStringLiteral("- %1（合成扫描页：无文本层）\n")
                          .arg(QFileInfo(scanned).fileName());
        }
    }

    report += QStringLiteral("\n## 逐页数据\n\n");
    report += QStringLiteral(
        "| 文件 | 页 | 非空行 | exact | trim | 不一致 | 零框行 | 落库框 | ga框 | 视觉行 | "
        "框/行 | 跨行框 | 逐行ms | 类/备注 |\n"
        "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");

    QVector<PageStat> stats;
    // 双栏差异模式展示：attention 论文中含 Table 3 的页，前若干视觉行逐行 dump
    QString dump;
    bool dumpDone = false;

    for (const QString &f : files) {
        QPdfDocument doc;
        if (doc.load(f) != QPdfDocument::Error::None) {
            report += QStringLiteral("\n**无法加载：%1**\n").arg(QFileInfo(f).fileName());
            continue;
        }
        const QString fname = QFileInfo(f).fileName();
        const int n = doc.pageCount();
        for (int pi = 0; pi < n; ++pi) {
            QElapsedTimer tm;
            tm.start();
            const QPdfSelection all = doc.getAllText(pi);
            const qreal gaCost = qreal(tm.elapsed());
            QString text = all.text();
            if (text.isNull())
                text.clear();

            PageStat s;
            s.file = fname;
            s.page = pi + 1;
            s.chars = text.size();
            s.gaCostMs = gaCost;
            s.gaPoly = all.bounds().size();
            s.tag = (text.contains(QStringLiteral("Table ")) || text.contains(QStringLiteral("Figure "))
                     || text.contains(QStringLiteral("图")) || text.contains(QStringLiteral("表")))
                        ? QStringLiteral("表/图页")
                        : QStringLiteral("正文");

            // ---- 扫描页分支：text() 为空 → 落 scan_empty 占位行（记录实际写法）----
            if (text.trimmed().isEmpty()) {
                s.note = QStringLiteral("无文本层 → scan_empty 占位行");
                stats << s;
                report += QStringLiteral(
                              "| %1 | %2 | — | — | — | — | — | — | — | — | — | — | — | %3 |\n")
                              .arg(fname, QString::number(s.page), s.note);
                continue;
            }

            // ---- \n 切行（保留字符区间）----
            struct LR
            {
                int start, len;
                QString text;
            };
            QVector<LR> lines;
            int cursor = 0;
            for (int i = 0; i <= text.size(); ++i) {
                if (i == text.size() || text[i] == QLatin1Char('\n')) {
                    LR lr;
                    lr.start = cursor;
                    lr.len = i - cursor;
                    lr.text = text.mid(cursor, i - cursor);
                    lines << lr;
                    cursor = i + 1;
                }
            }
            s.lines = lines.size();
            for (const LR &lr : lines)
                if (!lr.text.trimmed().isEmpty())
                    ++s.nonEmpty;

            // ---- 逐行 getSelectionAtIndex：回环比对 + 收多边形 ----
            QElapsedTimer tm2;
            tm2.start();
            QVector<PageLines::BoxGeom> geoms;
            QVector<int> geomOwner; // 框 → 所属 \n 行下标（平行数组，分组函数不感知）
            QVector<int> linePoly(lines.size(), 0);
            for (int li = 0; li < lines.size(); ++li) {
                const LR &lr = lines[li];
                if (lr.text.trimmed().isEmpty())
                    continue;
                const QPdfSelection sub = doc.getSelectionAtIndex(pi, lr.start, lr.len);
                const QString rt = sub.text();
                if (rt == lr.text)
                    ++s.exactMatch;
                else if (rt.trimmed() == lr.text.trimmed())
                    ++s.trimMatch;
                else
                    ++s.textDiff;
                const QList<QPolygonF> polys = sub.bounds();
                linePoly[li] = polys.size();
                if (polys.isEmpty())
                    ++s.zeroPoly;
                for (const QPolygonF &poly : polys) {
                    const QRectF br = poly.boundingRect();
                    PageLines::BoxGeom g;
                    g.top = br.top();
                    g.bottom = br.bottom();
                    g.x1 = br.left();
                    g.x2 = br.right();
                    g.h = br.height();
                    geoms << g;
                    geomOwner << li;
                }
            }
            s.lineCostMs = qreal(tm2.elapsed());
            s.polyTotal = geoms.size();

            // ---- 视觉行分组（与落库共用函数，按框下标直返）----
            int rows = 0;
            qreal band = 0;
            const QVector<int> assign = PageLines::assignVisualRows(geoms, &rows, &band);
            s.visRows = rows;
            s.boxesPerRow = rows > 0 ? qreal(geoms.size()) / rows : 0;
            for (int li = 0; li < lines.size(); ++li) {
                QSet<int> bands;
                for (int gi = 0; gi < geoms.size(); ++gi)
                    if (geomOwner[gi] == li)
                        bands << assign[gi];
                if (bands.size() > 1)
                    ++s.multiBandLines;
            }
            stats << s;

            report += QStringLiteral(
                          "| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 | %9 | %10 | %11 | %12 | %13 | %14 |\n")
                          .arg(fname, QString::number(s.page), QString::number(s.nonEmpty),
                               QString::number(s.exactMatch), QString::number(s.trimMatch),
                               QString::number(s.textDiff), QString::number(s.zeroPoly),
                               QString::number(s.polyTotal), QString::number(s.gaPoly),
                               QString::number(s.visRows), QString::number(s.boxesPerRow, 'f', 1),
                               QString::number(s.multiBandLines), QString::number(s.lineCostMs, 'f', 1),
                               s.tag);

            // ---- 双栏差异模式展示：attention 含 Table 3 的页 dump 前 14 个视觉行 ----
            if (!dumpDone && fname.contains(QStringLiteral("1706.03762"))
                && text.contains(QStringLiteral("Table 3"))) {
                dumpDone = true;
                dump += QStringLiteral("\n### 双栏差异模式样本：%1 第 %2 页（含 Table 3）前 14 视觉行\n\n")
                            .arg(fname).arg(s.page);
                dump += QStringLiteral("| 视觉行 | 框数 | 各框(行文本前 30 字 @x1) |\n|---|---|---|\n");
                for (int row = 0; row < qMin(rows, 14); ++row) {
                    QStringList cells;
                    int boxCount = 0;
                    for (int gi = 0; gi < geoms.size(); ++gi) {
                        if (assign[gi] != row)
                            continue;
                        ++boxCount;
                        const LR &lr = lines[geomOwner[gi]];
                        cells << QStringLiteral("%1@%2")
                                     .arg(lr.text.trimmed().left(30),
                                          QString::number(geoms[gi].x1, 'f', 0));
                    }
                    dump += QStringLiteral("| %1 | %2 | %3 |\n")
                                .arg(QString::number(row), QString::number(boxCount),
                                     cells.join(QStringLiteral("<br>")));
                }
                dump += QStringLiteral("\n（预期形态：双栏页同一视觉行出现左右两栏各一条框——"
                                       "栏内阅读顺序由 x 排序在消费侧重建，page_blocks 只存几何事实。）\n");
            }
        }
    }

    // ---- 分类汇总 ----
    report += QStringLiteral("\n## 分类汇总\n\n");
    struct Agg
    {
        QString key;
        int pages = 0, nonEmpty = 0, exact = 0, trim = 0, diff = 0, zeroPoly = 0,
            multiBand = 0, poly = 0, ga = 0;
        qreal lineMs = 0, gaMs = 0;
    };
    QHash<QString, Agg> aggs;
    for (const PageStat &s : stats) {
        Agg &a = aggs[s.file + QLatin1Char('|') + s.tag];
        a.key = s.file + QStringLiteral(" · ") + s.tag;
        ++a.pages;
        a.nonEmpty += s.nonEmpty;
        a.exact += s.exactMatch;
        a.trim += s.trimMatch;
        a.diff += s.textDiff;
        a.zeroPoly += s.zeroPoly;
        a.multiBand += s.multiBandLines;
        a.poly += s.polyTotal;
        a.ga += s.gaPoly;
        a.lineMs += s.lineCostMs;
        a.gaMs += s.gaCostMs;
    }
    report += QStringLiteral("| 样本 · 类 | 页数 | 非空行 | exact | trim | 不一致 | 零框行 | 跨行框 | "
                             "落库框数 | getAllText框 | 逐行耗时/页 | getAllText/页 |\n"
                             "|---|---|---|---|---|---|---|---|---|---|---|---|\n");
    for (const Agg &a : aggs) {
        const int matched = a.exact + a.trim;
        const qreal rate = a.nonEmpty > 0 ? 100.0 * matched / a.nonEmpty : 0;
        report += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 | %9 | %10 | %11ms | %12ms "
                                 "（配对率 %13%）\n")
                      .arg(a.key, QString::number(a.pages), QString::number(a.nonEmpty),
                           QString::number(a.exact), QString::number(a.trim),
                           QString::number(a.diff), QString::number(a.zeroPoly),
                           QString::number(a.multiBand), QString::number(a.poly),
                           QString::number(a.ga), QString::number(a.lineMs / qMax(a.pages, 1), 'f', 1),
                           QString::number(a.gaMs / qMax(a.pages, 1), 'f', 1),
                           QString::number(rate, 'f', 1));
    }

    report += QStringLiteral("\n## 扫描页占位行实际写法\n\n");
    report += QStringLiteral(
        "text() 为空的页落一行占位（box_no/line_no 均为 0）：\n\n"
        "```sql\nINSERT INTO page_blocks(path,page,box_no,line_no,line_text,match_status,"
        "bbox_json,block_kind) VALUES(<path>,<page>,0,0,'','unmatched','[]','scan_empty');\n```\n");

    report += dump;

    // ---- 判读核对表（只填数，判定由人下）----
    report += QStringLiteral("\n## 判读核对表（数据就位，判定在人）\n\n");
    int totNonEmpty = 0, totMatched = 0, totDiff = 0, totZero = 0, totMulti = 0, totScan = 0;
    for (const PageStat &s : stats) {
        totNonEmpty += s.nonEmpty;
        totMatched += s.exactMatch + s.trimMatch;
        totDiff += s.textDiff;
        totZero += s.zeroPoly;
        totMulti += s.multiBandLines;
        if (!s.note.isEmpty())
            ++totScan;
    }
    report += QStringLiteral(
                  "- 全局行级配对率（exact+trim）/ 非空行：%1 / %2（%3%）——门槛：单栏页 ~100%\n"
                  "- trim 后仍不一致的行（降级 unmatched）：**%4**\n"
                  "- 有文字零框的行（落库无几何可存）：**%5**\n"
                  "- 同行文本框跨多个视觉行（分组规则异常信号）：**%6**\n"
                  "- 扫描页（scan_empty 分支）：**%7** 页\n"
                  "- 逐行 getSelectionAtIndex 开销：见分类汇总「逐行耗时/页」列（用户关注的"
                  "「100 页几千次调用」成本以此数为准）\n")
                  .arg(QString::number(totMatched), QString::number(totNonEmpty),
                       QString::number(totNonEmpty > 0 ? 100.0 * totMatched / totNonEmpty : 0, 'f', 2),
                       QString::number(totDiff), QString::number(totZero),
                       QString::number(totMulti), QString::number(totScan));
    report += QStringLiteral("\n（原始数据即上表——通过与否、主路径定夺由人工依据本报告定。）\n");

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
