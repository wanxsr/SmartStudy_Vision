// ===== PDF 解析管线：文本层抽取为主，抽不出文字的页（扫描件/纯图页）渲染成页图
//        交给视觉 OCR 兜底（PdfOcr）。文本抽取跑在 QtConcurrent 后台线程，逐页进度经
//        stateChanged 上报；扫描页 OCR 在 GUI 线程串行（在线请求）。全部合并后一次性
//        finished（调用方落 PdfDocStore：页文本 → pdf_docs，行框几何 → page_blocks）。
//        同一时刻至多一个解析在跑。
//        行框旁路（2026-11-13）：\n 行区间 → getSelectionAtIndex 逐行取框 → 回环核对
//        → 视觉行分组（pagelinegroup.h），质量实测见 docs/probes/p0a_align2_report.md
//        （五类页 35282 行回环 100%）。扫描页落 scan_empty 占位行。
//        ⚠ QtPdf API 核对点：本文件是全项目唯一触碰 QPdfDocument 的地方——
//        安装 Qt PDF 组件后首次编译，若 load/getAllText/render/getSelectionAtIndex
//        签名与所用 Qt 版本有出入，只改本目录 pdfparser.cpp 里的 extractPdfSync/
//        buildPageBoxes 两处即可。
#ifndef PDFPARSER_H
#define PDFPARSER_H

#include <QObject>
#include <QString>
#include <QVector>
#include <atomic>
#include <memory>

#include "pdfdocstore.h" // PdfPageText

class PdfOcr;

class PdfParser : public QObject
{
    Q_OBJECT
public:
    explicit PdfParser(QObject *parent = nullptr);

    // 是否具备解析能力（编译期装了 Qt PDF 组件；未装时 startAsync 直接报可行动错误）
    static bool available();

    // 扫描页视觉 OCR 的页数上限（免费视觉模型串行较慢，防爆量；超出记日志跳过）
    static constexpr int kMaxOcrPages = 80;

    void startAsync(const QString &pdfPath);
    void stop();
    bool busy() const { return m_busy; }

signals:
    void stateChanged(const QString &info); // 解析第 i/N 页… / 识别扫描页…（PdfOcr 透传）
    void finished(const QString &pdfPath, const QVector<PdfPageText> &pages,
                  const QVector<PdfBox> &boxes); // boxes = 行框几何（page_blocks 落库）
    void failed(const QString &pdfPath, const QString &reason);

private:
    // 扫描页兜底与收尾（GUI 线程）：PdfOcr 的 finished/failed 在此并回页集
    void proceedOcrResult(const QString &pdfPath, const QHash<int, QString> &ocrTexts,
                          bool ocrOk, const QString &failReason);
    void finishWithPages(const QString &pdfPath, const QVector<PdfPageText> &pages,
                         const QString &warn = QString());

    QString m_path;
    bool m_busy = false;
    PdfOcr *m_ocr = nullptr;
    QVector<PdfPageText> m_ocrPages; // 等扫描页 OCR 回填的页集（OCR 阶段的中间态）
    QVector<PdfBox> m_pendingBoxes;  // 行框几何中间态（有扫描页时等 OCR 完成后随 finished 发出）
    // shared_ptr 承载代次：QtConcurrent 的 worker lambda 按值捕获它，PdfParser 先亡
    // 也能安全读代次（裸 this 解引用在析构竞态下是 UAF——同 QaAgent 的实审修复模式）
    std::shared_ptr<std::atomic<int>> m_generation{std::make_shared<std::atomic<int>>(0)};
};

#endif // PDFPARSER_H
