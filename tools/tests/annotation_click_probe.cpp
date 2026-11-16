// ===== 批注 v2 点击行框交互离屏探针（2026-11-16）=====
// QT_QPA_PLATFORM=offscreen 实例化真实 PaperLibraryWidget，端到端验证：
//   A. 布局公式 ↔ QPdfView 实际布局：用预测的 totalW/totalH 对照 hbar/vbar 的
//      maximum+视口尺寸（注意不能用 jump 后的 vbar VALUE 当真值——Qt 布局更新后
//      滚动值不重锚，读到的是旧布局遗留值，实测教训）
//   B. 点击→批注全链路 ×2（两页各一行 + 同页诱饵行验 y 灵敏度）：合成
//      MouseButtonRelease（视口坐标按几何反推）→ eventFilter→pagePointAtViewport
//      →行框命中→QInputDialog（定时器注入文本并 accept）→addPaperAnnotation，
//      核 DB 行的 page/quote/pos_json；命中诱饵行=映射偏移，quote 断言即失败
//   C. 点页面空白处不产生批注；批注按钮计数同步
// 用法：见 tools/annotation_click_probe.sh（编译运行一步完成）。
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QListWidget>
#include <QMargins>
#include <QMouseEvent>
#include <QObject>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfView>
#include <QPdfWriter>
#include <QPushButton>
#include <QRectF>
#include <QScrollBar>
#include <QPlainTextEdit>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <cmath>
#include <cstdio>

#include "historystore.h"
#include "paperlibrarywidget.h"
#include "pdfdocstore.h"

static int g_fail = 0;
#define CHECK(cond, msg)                                     \
    do {                                                     \
        if (!(cond)) {                                       \
            std::printf("[FAIL] %s\n", msg);                 \
            ++g_fail;                                        \
        } else {                                             \
            std::printf("[ok] %s\n", msg);                 \
        }                                                    \
    } while (0)

// bboxJson 组装：[[x1,y1,x2,y2,…]]（页点坐标多边形）
static QString makeBoxJson(const QRectF &r)
{
    QJsonArray poly;
    poly.append(r.left());
    poly.append(r.top());
    poly.append(r.right());
    poly.append(r.top());
    poly.append(r.right());
    poly.append(r.bottom());
    poly.append(r.left());
    poly.append(r.bottom());
    QJsonArray outer;
    outer.append(poly);
    return QString::fromUtf8(QJsonDocument(outer).toJson(QJsonDocument::Compact));
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // 隔离 org/app：探针不碰真实库（AppDataLocation 随 org/app 变）
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYingAnnProbe"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYingAnnProbe"));
    QApplication app(argc, argv);
    std::setvbuf(stdout, nullptr, _IONBF, 0); // 崩溃/断言前输出不丢
    // 隔离库跨运行累积旧批注（size 断言会翻车）——每跑清一次
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .removeRecursively();

    // jump 后抽事件等滚动稳定
    auto navi_jump_settle = [](QPdfView *view, int page) {
        view->pageNavigator()->jump(page, QPointF(), view->zoomFactor());
        for (int i = 0; i < 30; ++i) {
            QApplication::processEvents();
            QThread::msleep(10);
        }
    };

    // ---- 造一份 2 页真 PDF（QPdfWriter 空页即可：行框是合成数据，与画面无关）----
    const QString pdfPath = QCoreApplication::applicationDirPath()
                            + QStringLiteral("/ann_probe.pdf");
    {
        QPdfWriter w(pdfPath);
        w.setResolution(72); // 1 writer 单位 = 1 页点（与 pagePointSize 同系）
        // 单个 painter 跨页（QPdfWriter 的文档在 QPainter::end 时定稿——
        // 分两个 painter 画会覆盖成 1 页，此坑已实测）
        QPainter p(&w);
        p.fillRect(QRect(0, 0, 100, 100), Qt::white); // 页 1
        w.newPage();
        p.fillRect(QRect(0, 0, 100, 100), Qt::white); // 页 2
    }
    const QFileInfo fi(pdfPath);
    CHECK(fi.size() > 0, "测试 PDF 已生成");

    // ---- 解析记录 + 合成行框入库（页 1 一行；页 2 目标行+诱饵行）----
    QVector<PdfPageText> pages;
    for (int i = 1; i <= 2; ++i)
        pages.append({ i, QStringLiteral("probe page %1").arg(i), false });
    PdfDocStore::instance().replacePages(pdfPath, fi.size(),
                                         fi.lastModified().toMSecsSinceEpoch(), pages);
    QVector<PdfBox> boxes;
    PdfBox b1;
    b1.page = 1;
    b1.boxNo = 0;
    b1.lineNo = 0;
    b1.lineText = QStringLiteral("first page target line");
    b1.matchStatus = QStringLiteral("matched");
    b1.bboxJson = makeBoxJson(QRectF(200, 300, 250, 16)); // 页点坐标
    b1.blockKind = QStringLiteral("text");
    boxes.append(b1);
    PdfBox b2 = b1;
    b2.page = 2;
    b2.lineText = QStringLiteral("second page target line");
    b2.bboxJson = makeBoxJson(QRectF(180, 420, 220, 16));
    boxes.append(b2);
    PdfBox decoy = b2; // y 灵敏度诱饵：目标行下方 30pt（映射偏 >~24px 必命中它→FAIL）
    decoy.boxNo = 1;
    decoy.lineNo = 1;
    decoy.lineText = QStringLiteral("decoy line below target");
    decoy.bboxJson = makeBoxJson(QRectF(180, 450, 220, 16));
    boxes.append(decoy);
    PdfDocStore::instance().replacePageBlocks(pdfPath, fi.size(),
                                              fi.lastModified().toMSecsSinceEpoch(), boxes);
    std::printf("[diag] blocksFor=%d freshParse=%d size=%lld\n",
                PdfDocStore::instance().blocksFor(pdfPath).size(),
                int(PdfDocStore::instance().hasFreshParse(pdfPath)), fi.size());

    // ---- 实例化真实 widget 并打开文献（经列表双击信号 = 真实 openPaper 路径）----
    PaperLibraryWidget w;
    auto *list = w.findChild<QListWidget *>();
    CHECK(list != nullptr && list->count() == 1, "文献列表已含探针 PDF");
    if (!list || list->count() < 1)
        return 1;
    emit list->itemDoubleClicked(list->item(0)); // 打开（QPdfDocument::load）
    for (int i = 0; i < 20; ++i) {
        QApplication::processEvents();
        QThread::msleep(10);
    }
    auto *view = w.findChild<QPdfView *>();
    CHECK(view != nullptr, "内嵌 QPdfView 就位");
    if (!view)
        return 1;
    // 开启批注模式（按文本找——findChild<QToolButton*> 会先命中搜索框的清除按钮）
    QToolButton *modeBtn = nullptr;
    for (auto *tb : w.findChildren<QToolButton *>())
        if (tb->text() == QStringLiteral("✏ 批注"))
            modeBtn = tb;
    CHECK(modeBtn != nullptr, "批注模式钮存在");
    if (modeBtn)
        modeBtn->setChecked(true);
    std::printf("[diag] modeBtn checked=%d text=%s\n", int(modeBtn->isChecked()),
                modeBtn ? modeBtn->text().toLocal8Bit().constData() : "?");
    QPdfDocument *realDoc = view->document();
    // QPdfDocument::load 后解析异步——等 Ready 再取页数（否则 pageCount=0）
    for (int i = 0; i < 200 && (!realDoc || realDoc->status() != QPdfDocument::Status::Ready
                                || realDoc->pageCount() < 2);
         ++i) {
        QApplication::processEvents();
        QThread::msleep(10);
    }
    CHECK(realDoc != nullptr && realDoc->pageCount() == 2, "QPdfDocument 载入 2 页");
    if (!realDoc || realDoc->pageCount() < 2)
        return 1;
    // show + 定尺寸 + 抽事件：让 QPdfView 用稳定视口重算布局
    w.resize(1000, 640);
    w.show();
    for (int i = 0; i < 60; ++i) {
        QApplication::processEvents();
        QThread::msleep(10);
    }

    const QMargins mg = view->documentMargins();
    const int spacing = view->pageSpacing();
    const int vw = view->viewport()->width();
    const int vh = view->viewport()->height();
    const int availW = vw - mg.left() - mg.right();
    CHECK(availW > 0, "视口可用宽度为正");
    auto *navi = view->pageNavigator();
    auto *vbar = view->verticalScrollBar();
    auto *hbar = view->horizontalScrollBar();

    // 同源几何（与 widget 私有公式一致：pts*res 截断→scale→取整；A 组用滚动条范围锚定）
    const qreal res = QGuiApplication::primaryScreen()
                          ? QGuiApplication::primaryScreen()->logicalDotsPerInch() / 72.0
                          : 1.0;
    QVector<QSize> sizes(realDoc->pageCount());
    int totalW = 0;
    for (int p = 0; p < realDoc->pageCount(); ++p) {
        const QSize ps = (realDoc->pagePointSize(p) * res).toSize();
        const qreal pageScale = qreal(availW) / qreal(ps.width());
        sizes[p] = QSizeF(ps.width() * pageScale, ps.height() * pageScale).toSize();
        totalW = qMax(totalW, sizes[p].width());
    }
    totalW += mg.left() + mg.right();

    // ---- A. 公式预测的布局总宽/总高 ↔ 双滚动条范围（当前布局的可靠真值）----
    {
        // 注意 QPdfView 源码在最后一页后也累加 spacing（documentSize 含尾间距）
        int predictedH = mg.top() + mg.bottom();
        for (int p = 0; p < realDoc->pageCount(); ++p)
            predictedH += sizes[p].height() + spacing;
        const int hbarDiff = hbar->maximum() - qMax(0, totalW - vw);
        const int vbarDiff = vbar->maximum() - qMax(0, predictedH - vh);
        CHECK(qAbs(hbarDiff) <= 1, QString("hbar 范围锚定（差 %1px）").arg(hbarDiff).toLocal8Bit().constData());
        CHECK(qAbs(vbarDiff) <= 1, QString("vbar 范围锚定（差 %1px）").arg(vbarDiff).toLocal8Bit().constData());
    }

    // 视口坐标反推：布局点 - 滚动偏移（页 p 上页点 pt 的像素位置）
    auto vpOfPt = [&](int p, const QPointF &pt) {
        const int pageX = (qMax(totalW, vw) - sizes[p].width()) / 2;
        const QSizeF pts = realDoc->pagePointSize(p);
        int pageY = mg.top();
        for (int i = 0; i < p; ++i)
            pageY += sizes[i].height() + spacing;
        const QPointF layoutPt(pageX + pt.x() * sizes[p].width() / pts.width(),
                               pageY + pt.y() * sizes[p].height() / pts.height());
        return QPointF(layoutPt.x() - hbar->value(), layoutPt.y() - vbar->value());
    };

    // ---- B1. 页 1：点目标行框中心 → 批注落库（quote/页号/pos_json 全核）----
    navi_jump_settle(view, 0);
    {
        const QRectF box(200, 300, 250, 16);
        const QPointF vp = vpOfPt(0, box.center());
        QTimer inject;
        inject.setSingleShot(true);
        QObject::connect(&inject, &QTimer::timeout, &app, [] {
            QWidget *modal = QApplication::activeModalWidget();
            std::printf("[diag] B1 modal=%p\n", modal ? modal : nullptr);
            if (!modal)
                return;
            if (auto *ed = modal->findChild<QPlainTextEdit *>())
                ed->setPlainText(QStringLiteral("第一页批注"));
            static_cast<QDialog *>(modal)->accept();
        });
        inject.start(400);
        QMouseEvent rel(QEvent::MouseButtonRelease, vp, vp, Qt::LeftButton,
                        Qt::LeftButton, Qt::NoModifier);
        const bool filtered = QApplication::sendEvent(view->viewport(), &rel);
        std::printf("[diag] B1 vp=(%.1f,%.1f) sendEvent filtered=%d scroll=(%d,%d)\n",
                    vp.x(), vp.y(), int(filtered), hbar->value(), vbar->value());
        for (int i = 0; i < 60; ++i) {
            QApplication::processEvents();
            QThread::msleep(10);
        }
    }
    {
        const auto anns = HistoryStore::instance().annotationsFor(pdfPath);
        CHECK(anns.size() == 1, "页 1 点击批注已落库（1 条）");
        if (anns.size() == 1) {
            CHECK(anns[0].page == 1, "批注页号=1（1 基）");
            CHECK(anns[0].quote == QStringLiteral("first page target line"),
                  "quote=页 1 命中行框原文");
            CHECK(anns[0].posJson.contains(QStringLiteral("[200,300")),
                  "pos_json=页 1 行框几何");
            CHECK(anns[0].note == QStringLiteral("第一页批注"), "note=注入的批注内容");
        }
    }

    // ---- B2. 页 2：点目标行中心（旁有诱饵行——映射偏了会命中诱饵，quote 断言必败）----
    navi_jump_settle(view, 1);
    {
        const QRectF box(180, 420, 220, 16);
        const QPointF vp = vpOfPt(1, box.center());
        QTimer inject;
        inject.setSingleShot(true);
        QObject::connect(&inject, &QTimer::timeout, &app, [] {
            QWidget *modal = QApplication::activeModalWidget();
            if (!modal)
                return;
            if (auto *ed = modal->findChild<QPlainTextEdit *>())
                ed->setPlainText(QStringLiteral("这是探针批注"));
            static_cast<QDialog *>(modal)->accept();
        });
        inject.start(400);
        QMouseEvent rel(QEvent::MouseButtonRelease, vp, vp, Qt::LeftButton,
                        Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &rel);
        for (int i = 0; i < 60; ++i) {
            QApplication::processEvents();
            QThread::msleep(10);
        }
    }
    {
        const auto anns = HistoryStore::instance().annotationsFor(pdfPath);
        CHECK(anns.size() == 2, "页 2 点击批注已落库（共 2 条）");
        if (anns.size() == 2) {
            CHECK(anns[1].page == 2, "批注页号=2（1 基）");
            CHECK(anns[1].quote == QStringLiteral("second page target line"),
                  "quote=页 2 目标行（未误命中诱饵行）");
            CHECK(anns[1].posJson.contains(QStringLiteral("[180,420")),
                  "pos_json=页 2 行框几何");
            CHECK(anns[1].note == QStringLiteral("这是探针批注"), "note=注入的批注内容");
        }
        QString btnText;
        const auto btns = w.findChildren<QPushButton *>();
        for (auto *b : btns)
            if (b->text().startsWith(QStringLiteral("批注")))
                btnText = b->text();
        CHECK(btnText == QStringLiteral("批注 2"), "「批注 N」计数=2");
    }

    // ---- C. 点页面空白处（远离任何行框）不产生批注 ----
    {
        const QPointF vp = vpOfPt(1, QPointF(100, 780));
        QMouseEvent rel(QEvent::MouseButtonRelease, vp, vp, Qt::LeftButton,
                        Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &rel);
        for (int i = 0; i < 20; ++i) {
            QApplication::processEvents();
            QThread::msleep(10);
        }
        CHECK(HistoryStore::instance().annotationsFor(pdfPath).size() == 2,
              "空白处点击不产生批注");
    }

    QFile::remove(pdfPath);
    if (g_fail == 0) {
        std::printf("ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILED\n", g_fail);
    return 1;
}
