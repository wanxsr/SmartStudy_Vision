// ===== page_blocks 落库自测（非产品代码）=====
// 验证 PdfDocStore 行框几何层：DDL 建表、replacePageBlocks/blocksFor 回环、
// 三处 pdf_docs 删除点的级联（replacePages 清旧 / pagesFor 指纹过期自删 / removePdf）、
// scan_empty 占位行回环。用独立 org/app 隔离（同 subtitlecache_selftest 配方），
// 绝不触碰真实 history.db。算法层（视觉行分组/逐行取框）由 pdf_align2_probe.sh 验证，
// 本测只打存储与级联语义。
// 链接（同 subtitlecache 配方）：pdfdocstore.cpp + historystore.cpp + logger.cpp.obj
#include "pdfdocstore.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool cond, const char *detail = "")
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                (detail && *detail) ? "  " : "", detail);
    if (!cond)
        ++g_fail;
}

static PdfBox makeBox(int page, int boxNo, int lineNo, const QString &text, const char *status,
                      const char *kind)
{
    PdfBox b;
    b.page = page;
    b.boxNo = boxNo;
    b.lineNo = lineNo;
    b.lineText = text;
    b.matchStatus = QString::fromUtf8(status);
    b.bboxJson = QStringLiteral("[[100,%1,300,%1]]").arg(50 + lineNo * 12);
    b.blockKind = QString::fromUtf8(kind);
    return b;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    // 独立 org/app：HistoryStore 在隔离目录建库，不碰真实数据
    QCoreApplication::setOrganizationName(QStringLiteral("SSVBlocksSelfTest"));
    QCoreApplication::setApplicationName(QStringLiteral("Test"));

    // 造一个真实存在的样本文件（指纹校验要求文件在磁盘上）
    const QString pdf = QCoreApplication::applicationDirPath()
                        + QStringLiteral("/selftest_sample.pdf");
    QFile f(pdf);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        std::printf("[FATAL] 样本文件创建失败\n");
        return 1;
    }
    f.write("%PDF-1.4 selftest payload\n");
    f.close();
    const QFileInfo fi(pdf);
    const qint64 size = fi.size();
    const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();

    // 1) 落库 + hasBlocks
    QVector<PdfBox> boxes;
    boxes << makeBox(1, 0, 0, QStringLiteral("Attention Is All You Need"), "matched", "text");
    boxes << makeBox(1, 1, 1, QStringLiteral("Abstract"), "matched", "text");
    boxes << makeBox(2, 0, 0, QString(), "unmatched", "scan_empty"); // 扫描页占位行
    check("replacePageBlocks",
          PdfDocStore::instance().replacePageBlocks(pdf, size, mtime, boxes));
    check("hasBlocks", PdfDocStore::instance().hasBlocks(pdf));

    // 2) 回环 + 字段保真 + 排序（page, box_no）
    const QVector<PdfBox> rt = PdfDocStore::instance().blocksFor(pdf);
    check("blocksFor 数量", rt.size() == 3);
    if (rt.size() == 3) {
        check("box1 line_no", rt[0].lineNo == 0 && rt[0].blockKind == QStringLiteral("text")
                                  && rt[0].matchStatus == QStringLiteral("matched"));
        check("box1 line_text", rt[0].lineText == QStringLiteral("Attention Is All You Need"));
        check("scan_empty 保真", rt[2].blockKind == QStringLiteral("scan_empty")
                                    && rt[2].matchStatus == QStringLiteral("unmatched")
                                    && rt[2].lineText.isEmpty());
        check("bbox_json 保真", rt[0].bboxJson == QStringLiteral("[[100,50,300,50]]"));
    }

    // 3) replacePages 级联清行框（同事务，防新旧混）
    QVector<PdfPageText> pages;
    PdfPageText p1;
    p1.page = 1;
    p1.text = QStringLiteral("replaced");
    pages << p1;
    check("replacePages ok", PdfDocStore::instance().replacePages(pdf, size, mtime, pages));
    check("replacePages 级联清行框", PdfDocStore::instance().blocksFor(pdf).isEmpty());
    check("replacePages 后 hasBlocks=false", !PdfDocStore::instance().hasBlocks(pdf));

    // 4) 重新落框 → removePdf 级联（pdf_docs + page_blocks 双删）
    check("重新落框", PdfDocStore::instance().replacePageBlocks(pdf, size, mtime, boxes));
    PdfDocStore::instance().removePdf(pdf);
    check("removePdf 级联清行框", PdfDocStore::instance().blocksFor(pdf).isEmpty());
    check("removePdf 清 pdf_docs", PdfDocStore::instance().pagesFor(pdf).isEmpty());

    // 5) 指纹过期自删（文件被改动 → size/mtime 不符 → 读取侧作废删除）
    check("重新落框(2)", PdfDocStore::instance().replacePageBlocks(pdf, size, mtime, boxes));
    QThread::msleep(20); // 保证 mtime 变化粒度
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) {
        std::printf("[FATAL] 样本文件追加失败\n");
        return 1;
    }
    f.write("modified\n");
    f.close();
    check("文件改动后 hasBlocks=false", !PdfDocStore::instance().hasBlocks(pdf));
    check("文件改动后 blocksFor 自删", PdfDocStore::instance().blocksFor(pdf).isEmpty());
    check("文件改动后 pagesFor 自删", PdfDocStore::instance().pagesFor(pdf).isEmpty());

    QFile::remove(pdf);
    std::printf("\n%s（失败 %d 项）\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
