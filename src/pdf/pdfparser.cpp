#include "pdfparser.h"

#include "logger.h"
#include "pdfocr.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QImage>
#include <QPointer>
#include <QSizeF>
#include <QtConcurrent>
#include <functional>

#ifdef HAVE_QTPDF
#include <QPdfDocument>
#include <QPdfSelection>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRectF>
#include "pagelinegroup.h" // 视觉行分组（与 tools/tests/pdf_align2_probe.cpp 共用同一实现）
#endif

namespace {

// 抽出文本少于该字符数 → 判为扫描页/纯图页，走视觉 OCR 兜底
constexpr int kScannedPageThreshold = 40;
// 扫描页渲染图宽（页文字要可读，1000px 免费视觉模型足够；高度按页面比例）
constexpr int kRenderWidth = 1000;

// 页图临时目录：%TEMP%/ssv_pdf_pages_<md5(路径)前12>/page_<n>.jpg
QString renderDirFor(const QString &pdfPath)
{
    const QString key = QString::fromUtf8(
        QCryptographicHash::hash(pdfPath.toUtf8(), QCryptographicHash::Md5).toHex().left(12));
    return QDir::temp().filePath(QStringLiteral("ssv_pdf_pages_%1").arg(key));
}

// 后台线程的一次抽取结果
struct PdfExtractResult
{
    QVector<PdfPageText> pages;
    QVector<PdfBox> boxes;                // 行框几何（page_blocks 落库用）
    QVector<QPair<int, QString>> ocrJobs; // {页号, 页图 jpg}：抽不出文本的扫描页
    QString error;                        // 非空 = 打不开/解析失败
};

#ifdef HAVE_QTPDF
// 行框几何旁路（page_blocks）：\n 行区间 → 逐行 getSelectionAtIndex 取框 →
// selection.text() 回环核对（matched/unmatched）→ PageLines::assignVisualRows 分视觉行号。
// rawText 必须是未 trim 的 getAllText().text()——它的字符偏移就是 selection 的索引空间。
// 配对质量实测（P0a-1v2，五类页 35282 非空行）：回环 100%、零框 0、降级 0；
// 分组规则与验证探针共用同一头实现（pagelinegroup.h），无两份漂移。
void buildPageBoxes(QPdfDocument &doc, int pageIdx, const QString &rawText, PdfExtractResult &r)
{
    // 扫描页/纯图页：占位行——区分「这页是扫描页」与「这页没解析」（用户定案语义）
    if (rawText.trimmed().isEmpty()) {
        PdfBox b;
        b.page = pageIdx + 1;
        b.matchStatus = QStringLiteral("unmatched");
        b.blockKind = QStringLiteral("scan_empty");
        r.boxes.append(b);
        return;
    }
    struct PolyRec
    {
        PageLines::BoxGeom geom;
        QString lineText; // trim 后行全文（同视觉行多框重复存，读侧免 join）
        QString bboxJson; // 该框多边形 [[x1,y1,…]]（页点坐标，原点左上）
        bool matched = false;
    };
    QVector<PolyRec> recs;
    int cursor = 0;
    for (int i = 0; i <= rawText.size(); ++i) {
        if (i != rawText.size() && rawText[i] != QLatin1Char('\n'))
            continue;
        const int lineStart = cursor;
        const int lineLen = i - cursor;
        const QString line = rawText.mid(lineStart, lineLen);
        cursor = i + 1;
        if (line.trimmed().isEmpty())
            continue;
        const QPdfSelection sel = doc.getSelectionAtIndex(pageIdx, lineStart, lineLen);
        const QString rt = sel.text();
        const bool matched = (rt == line) || (rt.trimmed() == line.trimmed());
        const QList<QPolygonF> polys = sel.bounds();
        if (polys.isEmpty())
            continue; // 有文字零框（实测未出现）：无几何可存，跳过不落框
        for (const QPolygonF &poly : polys) {
            QJsonArray pts;
            for (const QPointF &pt : poly) {
                pts.append(pt.x());
                pts.append(pt.y());
            }
            QJsonArray one;
            one.append(pts);
            const QRectF br = poly.boundingRect();
            PolyRec rec;
            rec.geom.top = br.top();
            rec.geom.bottom = br.bottom();
            rec.geom.x1 = br.left();
            rec.geom.x2 = br.right();
            rec.geom.h = br.height();
            rec.lineText = line.trimmed();
            rec.bboxJson = QString::fromUtf8(QJsonDocument(one).toJson(QJsonDocument::Compact));
            rec.matched = matched;
            recs.append(rec);
        }
    }
    if (recs.isEmpty())
        return;
    // 视觉行分组（与验证探针同一实现）；box_no = 视觉行升序、行内按 上缘→x1 排序后自增
    QVector<PageLines::BoxGeom> geoms;
    geoms.reserve(recs.size());
    for (const PolyRec &rec : recs)
        geoms.append(rec.geom);
    int rows = 0;
    const QVector<int> assign = PageLines::assignVisualRows(geoms, &rows);
    Q_UNUSED(rows);
    QVector<int> order(recs.size());
    for (int i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        if (assign[a] != assign[b])
            return assign[a] < assign[b];
        if (recs[a].geom.top != recs[b].geom.top)
            return recs[a].geom.top < recs[b].geom.top;
        return recs[a].geom.x1 < recs[b].geom.x1;
    });
    for (int slot = 0; slot < order.size(); ++slot) {
        const PolyRec &rec = recs[order[slot]];
        PdfBox b;
        b.page = pageIdx + 1;
        b.boxNo = slot;
        b.lineNo = assign[order[slot]];
        b.lineText = rec.lineText;
        b.matchStatus = rec.matched ? QStringLiteral("matched") : QStringLiteral("unmatched");
        b.bboxJson = rec.bboxJson;
        b.blockKind = QStringLiteral("text");
        r.boxes.append(b);
    }
}
#endif

// 同步抽取（QtConcurrent 工作线程调用）：文本层逐页抽取 + 扫描页渲染。
// 只经由入参（代次 g / 进度回调 progress / QPointer 守卫的 self）触碰外部世界，
// 不直接持有 PdfParser——析构竞态下安全退出。⚠ QtPdf API 核对点（见头注释）：
// load/getAllText/render 若与安装版本签名有出入，改本函数一处即可。
PdfExtractResult extractPdfSync(const std::shared_ptr<std::atomic<int>> &g, int gen,
                                const QString &pdfPath, const QString &dir,
                                const std::function<void(int, int)> &progress)
{
    PdfExtractResult r;
#ifdef HAVE_QTPDF
    QPdfDocument doc;
    const auto err = doc.load(pdfPath);
    if (err != QPdfDocument::Error::None) {
        r.error = QStringLiteral("无法打开 PDF（错误码 %1，文件可能损坏或加密）").arg(int(err));
        return r;
    }
    const int n = doc.pageCount();
    if (n <= 0) {
        r.error = QStringLiteral("PDF 无页面");
        return r;
    }
    QDir().mkpath(dir);
    r.pages.reserve(n);
    for (int page = 0; page < n; ++page) {
        if (g->load() != gen)
            return PdfExtractResult{}; // 已被 stop()/新任务作废：空结果由 gen 校验丢弃
        if (progress)
            progress(page + 1, n);
        PdfPageText p;
        p.page = page + 1;
        // ⚠ 空白页/无文字页的 text() 返回 null QString——直接入库会违反
        // pdf_docs.page_text 的 NOT NULL 约束（探针实测），先归一为空串。
        // raw 保留未 trim 文本：行框旁路的行偏移基准 = selection 索引空间（见 buildPageBoxes）
        const QString raw = doc.getAllText(page).text();
        buildPageBoxes(doc, page, raw, r);
        p.text = raw;
        if (p.text.isNull())
            p.text.clear();
        p.text = p.text.trimmed();
        if (p.text.size() < kScannedPageThreshold) {
            // 扫描页/纯图页：渲染成 jpg 交视觉 OCR 兜底
            const QSizeF ps = doc.pagePointSize(page);
            const QSize target(kRenderWidth,
                               qMax(200, int(kRenderWidth * ps.height() / qMax<qreal>(ps.width(), 1))));
            const QImage img = doc.render(page, target);
            if (!img.isNull()) {
                const QString jpg = QDir(dir).filePath(QStringLiteral("page_%1.jpg").arg(p.page));
                if (img.save(jpg, "JPG", 82))
                    r.ocrJobs.append({ p.page, jpg });
            }
        }
        r.pages.append(p);
    }
#else
    Q_UNUSED(g);
    Q_UNUSED(gen);
    Q_UNUSED(pdfPath);
    Q_UNUSED(dir);
    Q_UNUSED(progress);
    r.error = QStringLiteral("未安装 Qt PDF 组件");
#endif
    return r;
}

} // namespace

PdfParser::PdfParser(QObject *parent)
    : QObject(parent)
    , m_ocr(new PdfOcr(this))
{
    // 扫描页 OCR 的进度透传（TaskManager 把 stateChanged 接到任务行）
    connect(m_ocr, &PdfOcr::stateChanged, this, &PdfParser::stateChanged);
    connect(m_ocr, &PdfOcr::finished, this,
            [this](const QString &pdfPath, const QVector<QPair<int, QString>> &texts) {
                if (pdfPath != m_path || !m_busy)
                    return;
                QHash<int, QString> byPage;
                for (const auto &t : texts)
                    byPage.insert(t.first, t.second);
                proceedOcrResult(pdfPath, byPage, true, QString());
            });
    connect(m_ocr, &PdfOcr::failed, this,
            [this](const QString &pdfPath, const QString &reason) {
                if (pdfPath != m_path || !m_busy)
                    return;
                // OCR 失败降级：保留文本页结果继续完成（扫描页内容缺失，日志已记原因）
                proceedOcrResult(pdfPath, {}, false, reason);
            });
}

bool PdfParser::available()
{
#ifdef HAVE_QTPDF
    return true;
#else
    return false;
#endif
}

void PdfParser::startAsync(const QString &pdfPath)
{
    if (pdfPath.isEmpty())
        return;
    if (m_busy) {
        emit failed(pdfPath, QStringLiteral("已有 PDF 解析在跑"));
        return;
    }
    if (!available()) {
        emit failed(pdfPath,
                    QStringLiteral("未安装 Qt PDF 组件：请在 Qt MaintenanceTool → Qt 6.8.3 MinGW 64-bit"
                                   " → Additional Libraries 勾选「Qt PDF」后重新编译"));
        return;
    }
    m_busy = true;
    m_path = pdfPath;
    m_ocrPages.clear();
    m_pendingBoxes.clear();
    const int gen = ++(*m_generation);

    QPointer<PdfParser> self(this);
    const auto g = m_generation;
    const QString dir = renderDirFor(pdfPath);
    auto progress = [self, g, gen](int i, int n) {
        if (self && g->load() == gen)
            emit self->stateChanged(QStringLiteral("解析第 %1/%2 页…").arg(i).arg(n));
    };

    auto *watcher = new QFutureWatcher<PdfExtractResult>(this);
    connect(watcher, &QFutureWatcher<PdfExtractResult>::finished, this,
            [this, watcher, pdfPath, gen]() {
                watcher->deleteLater();
                if (gen != m_generation->load() || pdfPath != m_path || !m_busy)
                    return; // 已被 stop()/新任务作废
                const PdfExtractResult r = watcher->result();
                if (!r.error.isEmpty()) {
                    m_busy = false;
                    emit failed(pdfPath, r.error);
                    return;
                }
                m_pendingBoxes = r.boxes; // 行框随本次解析暂存（OCR 完成后一并发出）
                if (r.ocrJobs.isEmpty()) {
                    finishWithPages(pdfPath, r.pages);
                    return;
                }
                // 有扫描页：交视觉 OCR 兜底（超上限的页保留空文本并记日志）
                m_ocrPages = r.pages;
                QVector<PdfOcr::Page> jobs = r.ocrJobs;
                if (jobs.size() > kMaxOcrPages) {
                    Logger::instance().warn(
                        QStringLiteral("PDF %1：扫描页 %2 页超出识别上限 %3，超出部分不识别")
                            .arg(QFileInfo(pdfPath).fileName())
                            .arg(jobs.size())
                            .arg(kMaxOcrPages));
                    jobs.resize(kMaxOcrPages);
                }
                if (!m_ocr->available()) {
                    // 未配 Key：文本层结果照常完成，扫描页为无文字（日志说明）
                    Logger::instance().info(
                        QStringLiteral("PDF %1：未配置 API Key，%2 个扫描页跳过视觉识别")
                            .arg(QFileInfo(pdfPath).fileName())
                            .arg(jobs.size()));
                    finishWithPages(pdfPath, m_ocrPages);
                    return;
                }
                m_ocr->startAsync(pdfPath, jobs);
            });
    watcher->setFuture(
        QtConcurrent::run([g, gen, pdfPath, dir, progress]() -> PdfExtractResult {
            return extractPdfSync(g, gen, pdfPath, dir, progress);
        }));
}

void PdfParser::stop()
{
    ++(*m_generation);
    m_ocr->stop();
    m_busy = false;
}

void PdfParser::proceedOcrResult(const QString &pdfPath, const QHash<int, QString> &ocrTexts,
                                 bool ocrOk, const QString &failReason)
{
    // OCR 文字并回对应页（该页 ocr 标记置真）；识别不出的页保留空文本
    auto pages = m_ocrPages;
    if (ocrOk) {
        for (PdfPageText &p : pages) {
            const QString text = ocrTexts.value(p.page);
            if (!text.isEmpty()) {
                p.text = text;
                p.ocr = true;
            }
        }
    }
    m_ocrPages.clear();
    finishWithPages(pdfPath, pages,
                    ocrOk ? QString() : QStringLiteral("扫描页识别失败：%1").arg(failReason));
}

void PdfParser::finishWithPages(const QString &pdfPath, const QVector<PdfPageText> &pages,
                                const QString &warn)
{
    m_busy = false;
    if (!warn.isEmpty())
        Logger::instance().warn(
            QStringLiteral("PDF 解析（%1）：%2").arg(QFileInfo(pdfPath).fileName(), warn));
    emit finished(pdfPath, pages, m_pendingBoxes);
    m_pendingBoxes.clear();
}
