// PDF 讲义闭环 + 文献检索 联合离屏探针（QCoreApplication，无 GUI、无真库污染）：
//   Phase A：QPdfWriter 生成 3 页测试 PDF（自举）→ PdfParser 文本层解析 → PdfDocStore
//            落库/回读/新鲜度作废 → 关联表 → 对齐区间读写。
//   Phase B：LiteratureFinder 真实网络——S2 检索 "transformer" → 单篇匹配
//            "Attention Is All You Need" → arXiv PDF 真下载 + %PDF 头校验。
// 用法：tools/pdf_pipeline_probe.sh（g++ 直编所需源文件 + AppSettings stub 隔离 GUI）。
// 退出码 0=全部通过。QSettings org/app 用 ZhiYingProbe → history.db 落 Roaming/ZhiYingProbe/，
// 与主程序数据完全隔离。
#include "literaturefinder.h"
#include "logger.h"
#include "pdfdocstore.h"
#include "pdfparser.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPainter>
#include <QPdfWriter>
#include <QSettings>
#include <QTimer>
#include <cstdio>

static int g_fail = 0;
static void check(const char *name, bool ok, const QString &detail = QString())
{
    std::printf("[%s] %s%s\n", ok ? "PASS" : "FAIL", name,
                ok ? "" : (" — " + detail).toUtf8().constData());
    if (!ok)
        ++g_fail;
}

// 单发事件循环等待（回调式组件转同步；超时打印并返回 false）
template <typename Wait>
static bool waitSignal(Wait &&start, int timeoutMs)
{
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    bool fired = false;
    start([&loop, &fired]() {
        fired = true;
        loop.quit();
    });
    guard.start(timeoutMs);
    loop.exec();
    return fired;
}

int main(int argc, char **argv)
{
    // QPdfWriter/QPainter 依赖 QFontDatabase → 须 QGuiApplication（配 offscreen 平台，
    // 脚本里 QT_QPA_PLATFORM=offscreen；其余组件在 QCoreApplication 语义下照常工作）
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYingProbe"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYingProbe"));
    std::printf("== PDF 讲义闭环 + 文献检索 联合探针 ==\n");

    // ---------- Phase A：PDF 解析（真实 PDF 文本层 + 合成 PDF 空页写库）----------
    const QString workDir = QCoreApplication::applicationDirPath();
    const QString realPdf = QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/contest_work/aic_submit/"
        "知映-作品方案-技术报告.pdf");
    const bool hasReal = QFileInfo(realPdf).exists();
    const QString pdfPath = hasReal
                                ? realPdf
                                : (workDir + QStringLiteral("/probe_doc.pdf"));
    if (!hasReal) {
        // 兜底自举：合成 3 页（QPdfWriter 的文本抽取依字体嵌入方式而定，抽取不全是
        // 已知行为——此时全部判扫描页走 OCR 兜底，亦是合法路径）
        QPdfWriter writer(pdfPath);
        writer.setPageSize(QPageSize(QPageSize::A4));
        const QStringList pageTexts = {
            QStringLiteral("知映探针测试 第1页：线性表的定义与顺序存储，线性表是最基础的数据结构，"
                           "顺序存储把元素放在连续的内存单元中，支持随机访问。"),
            QStringLiteral("知映探针测试 第2页：二叉树的遍历方式，前序遍历先访问根节点再递归左右子树，"
                           "中序遍历先左子树再根再右子树，后序遍历最后访问根节点。"),
            QStringLiteral("知映探针测试 第3页：图的邻接矩阵存储，用二维数组表示顶点之间的边关系，"
                           "适合稠密图，空间复杂度为顶点数的平方。"),
        };
        QPainter painter(&writer);
        for (int i = 0; i < pageTexts.size(); ++i) {
            if (i > 0)
                writer.newPage();
            painter.drawText(QRect(1000, 1000, writer.width() - 2000, 3000), pageTexts.at(i));
        }
        painter.end();
    }
    check("A1 测试 PDF 就绪", QFileInfo(pdfPath).exists(),
          hasReal ? QStringLiteral("真实技术报告 PDF") : QStringLiteral("合成 PDF"));

    // 2) 解析（PdfParser QtConcurrent 后台）
    PdfParser parser;
    QVector<PdfPageText> parsed;
    QString parseError;
    bool parseDone = waitSignal(
        [&](const std::function<void()> &done) {
            QObject::connect(&parser, &PdfParser::finished,
                             [&done, &parsed](const QString &, const QVector<PdfPageText> &pages) {
                                 parsed = pages;
                                 done();
                             });
            QObject::connect(&parser, &PdfParser::failed, [&done, &parseError](const QString &,
                                                                              const QString &r) {
                parseError = r;
                done();
            });
            parser.startAsync(pdfPath);
        },
        60000);
    check("A2 解析完成（60s 超时内）", parseDone && parseError.isEmpty(), parseError);
    if (hasReal) {
        // 真实 PDF：文本层完好 → 断言文本层主路径
        int textPages = 0;
        for (const PdfPageText &p : parsed)
            if (p.text.size() >= 40)
                ++textPages;
        check("A3 真实 PDF 页数>0", parsed.size() > 0, QString::number(parsed.size()));
        check("A4 文本层页占比过半", textPages * 2 >= parsed.size(),
              QStringLiteral("%1/%2").arg(textPages).arg(parsed.size()));
        if (!parsed.isEmpty())
            std::printf("   首页前 30 字：%s\n",
                        parsed.first().text.left(30).toUtf8().constData());
        check("A5 页码 1-based 且升序",
              parsed.size() >= 2 && parsed.at(1).page == 2);
    } else {
        check("A3 合成 PDF 页数=3", parsed.size() == 3, QString::number(parsed.size()));
        check("A5 页码 1-based", !parsed.isEmpty() && parsed.last().page == parsed.size());
    }

    // 3) 落库 + 回读 + hasFreshParse
    {
        const QFileInfo fi(pdfPath);
        const qint64 size = fi.size();
        const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
        check("A7 replacePages 成功（含空文本页 NOT NULL 防御）",
              PdfDocStore::instance().replacePages(pdfPath, size, mtime, parsed));
        const auto back = PdfDocStore::instance().pagesFor(pdfPath);
        check("A8 pagesFor 回读条数", back.size() == parsed.size(),
              QString::number(back.size()));
        check("A9 hasFreshParse", PdfDocStore::instance().hasFreshParse(pdfPath));

        // 4) 关联表 link / pdfsForVideo / unlink
        const QString video = QStringLiteral("P:/robe_video.mp4");
        PdfDocStore::instance().link(video, pdfPath);
        check("A10 pdfsForVideo", PdfDocStore::instance().pdfsForVideo(video).size() == 1);

        // 5) 对齐区间写读
        QVector<PdfAlignRange> align = { { 1000, 30000, 1 }, { 31000, 60000, 2 } };
        PdfDocStore::instance().replaceAlign(video, pdfPath, align);
        const auto backAlign = PdfDocStore::instance().alignFor(video, pdfPath);
        check("A11 对齐区间回读", backAlign.size() == 2 && backAlign.at(1).page == 2);

        // 6) 新鲜度作废：重写文件（size 变）→ pagesFor 应返回空并删记录
        {
            QFile f(pdfPath);
            if (f.open(QIODevice::Append))
                f.write("probe-append");
        }
        check("A12 文件变更后解析作废", PdfDocStore::instance().pagesFor(pdfPath).isEmpty());
        // unlink 清关联
        PdfDocStore::instance().unlink(video, pdfPath);
        check("A13 unlink 后关联清空",
              PdfDocStore::instance().pdfsForVideo(video).isEmpty());
    }

    // ---------- Phase B：文献检索真实网络 ----------
    LiteratureFinder finder;
    {
        // B1 S2 检索
        QVector<PaperInfo> found;
        QString b1Err;
        const bool ok1 = waitSignal(
            [&](const std::function<void()> &done) {
                QObject::connect(&finder, &LiteratureFinder::searchFinished,
                                 [&done, &found](const QString &, const QVector<PaperInfo> &papers,
                                                 const QString &) {
                                     found = papers;
                                     done();
                                 });
                QObject::connect(&finder, &LiteratureFinder::failed,
                                 [&done, &b1Err](const QString &r) {
                                     b1Err = r;
                                     done();
                                 });
                finder.searchAsync(QStringLiteral("transformer attention"), 8);
            },
            45000);
        check("B1 S2/arXiv 检索完成", ok1 && b1Err.isEmpty(), b1Err);
        check("B2 结果非空且带标题", !found.isEmpty() && !found.first().title.isEmpty(),
              QString::number(found.size()));
        if (!found.isEmpty()) {
            std::printf("   首条：%s（%s，被引 %d）\n",
                        found.first().title.left(60).toUtf8().constData(),
                        found.first().source.toUtf8().constData(), found.first().citationCount);
        }

        // B2 单篇精确匹配：S2 可达时拿被引数（硬指标）；S2 不可达（本机网络实测 HTTP 0）
        // → arXiv 回退拿标题/摘要（无被引数）。断言按环境现实：拿到 title 即 PASS，
        // 被引数仅打印（S2 可达时应 ≥0）
        PaperInfo attn;
        QString b2Err;
        const bool ok2 = waitSignal(
            [&](const std::function<void()> &done) {
                QObject::connect(&finder, &LiteratureFinder::lookupFinished,
                                 [&done, &attn, &b2Err](const QString &, const PaperInfo &p,
                                                        const QString &reason) {
                                     attn = p;
                                     b2Err = reason;
                                     done();
                                 });
                finder.lookupAsync(QStringLiteral("Attention Is All You Need"));
            },
            45000);
        check("B3 精确匹配 Attention（S2 或 arXiv 回退）",
              ok2 && b2Err.isEmpty() && !attn.title.isEmpty(), b2Err);
        std::printf("   匹配源：%s，被引：%d\n",
                    attn.source.toUtf8().constData(), attn.citationCount);

        // B3 真下载一篇 arXiv PDF + %PDF 头校验（用检索结果里有 pdfUrl 的第一条，
        //    兜底 Attention 的 S2 openAccessPdf）
        PaperInfo dl = attn;
        if (dl.pdfUrl.isEmpty() && !found.isEmpty())
            for (const PaperInfo &p : found)
                if (!p.pdfUrl.isEmpty()) {
                    dl = p;
                    break;
                }
        if (!dl.pdfUrl.isEmpty()) {
            QString dlPath;
            QString dlErr;
            int lastPct = -1;
            const bool ok3 = waitSignal(
                [&](const std::function<void()> &done) {
                    QObject::connect(&finder, &LiteratureFinder::downloadFinished,
                                     [&done, &dlPath](const QString &path, const QString &) {
                                         dlPath = path;
                                         done();
                                     });
                    QObject::connect(&finder, &LiteratureFinder::failed,
                                     [&done, &dlErr](const QString &r) {
                                         dlErr = r;
                                         done();
                                     });
                    QObject::connect(&finder, &LiteratureFinder::downloadProgress,
                                     [&lastPct](int pct) { lastPct = pct; });
                    finder.downloadPdfAsync(dl, workDir + QStringLiteral("/probe_papers"));
                },
                120000);
            bool headOk = false;
            if (!dlPath.isEmpty()) {
                QFile f(dlPath);
                if (f.open(QIODevice::ReadOnly))
                    headOk = f.read(4) == "%PDF";
            }
            check("B4 PDF 真下载 + %PDF 头", ok3 && headOk && dlErr.isEmpty(),
                  dlErr.isEmpty() ? dlPath : dlErr);
            std::printf("   下载进度曾达 %d%%\n", lastPct);
        } else {
            std::printf("[SKIP] B4（检索结果均无 openAccessPdf 直链）\n");
        }
    }

    std::printf("\n%s（失败 %d 项）\n", g_fail == 0 ? "探针全部通过" : "探针存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
