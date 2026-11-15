// ===== PDF 讲义/论文库：解析页文本、视频↔PDF 关联、时刻↔页码对齐 的持久化（history.db）。
//        模式仿 DocAssetStore：表与 SQL 由本类自持，HistoryStore 只管连接；
//        全程 GUI 线程使用。新鲜度语义同 SubtitleCache/CardStore——PDF 文件被
//        改动/重新导出（size/mtime 不符）旧解析自动作废删除，绝不让对不上
//        页码的旧文本被引用。
#ifndef PDFDOCSTORE_H
#define PDFDOCSTORE_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

// 一页解析结果（页码 1-based，与阅读器/锚点口径一致）
struct PdfPageText
{
    int page = 0;
    QString text;
    bool ocr = false; // 该页文本是否来自视觉 OCR 兜底（扫描页）
};

// 一段「视频时刻 ↔ PDF 页」对齐区间（连续同页时刻已合并；区间按时间有序不重叠）
struct PdfAlignRange
{
    qint64 startMs = 0;
    qint64 endMs = 0; // 含端（下一区间起点前）
    int page = 0;
};

// 一个文字几何框（page_blocks 表一行 = 一个框）。语义口径（2026-11-13 用户定案）：
// line_no = bounds 框的视觉行序号（PageLines::assignVisualRows，y 升序 0 起），
// 不是 text() 按 \n 切分的行号（内容流顺序 ≠ 阅读顺序）；文本↔框配对由
// getSelectionAtIndex 逐行回环核对（P0a-1v2 实测 35282/35282 行 100%）。
struct PdfBox
{
    int page = 0;
    int boxNo = 0;       // 页内框号（视觉行升序、行内按 上缘→x1 排序后 0 起自增）
    int lineNo = 0;      // 视觉行序号
    QString lineText;    // 所属 \n 行全文（trim 后；同视觉行多框重复存；scan_empty/unmatched 为空）
    QString matchStatus; // matched = selection 回环核对通过 / unmatched = 降级（文本不可信）
    QString bboxJson;    // 该框多边形 [[x1,y1,x2,y2,…]]（页点坐标，原点左上；
                         //  QPdfView 叠加高亮需乘 zoomFactor + 视口偏移换算）
    QString blockKind;   // v1 收敛三值：text / scan_empty / unknown（表格/图/公式留给 P1）
};

class PdfDocStore : public QObject
{
    Q_OBJECT
public:
    static PdfDocStore &instance();

    // ---- 解析结果（整份替换；页文本来自文本层抽取 + 扫描页视觉 OCR 兜底）----
    bool replacePages(const QString &pdfPath, qint64 pdfSize, qint64 pdfMtimeMs,
                      const QVector<PdfPageText> &pages);
    // 读取全部页文本；文件不存在或指纹不符时作废删除旧解析并返回空表
    QVector<PdfPageText> pagesFor(const QString &pdfPath) const;
    // 是否已有与当前文件指纹一致的新鲜解析
    bool hasFreshParse(const QString &pdfPath) const;
    // 只读页数（2026-11-15 数据传输审计修）：与 pagesFor 的区别=指纹不符时**不删**
    //（返回 0）——供列表刷新等纯只读 UI 路径使用，杜绝"搜索框每按键都可能删解析"。
    // 作废删除只保留给消费型读取（pagesFor/blocksFor，读到旧数据必须丢弃）。
    int pageCountFor(const QString &pdfPath) const;

    // ---- 全文检索（FTS5，W2 溯源底座；2026-11-16）----
    // paper_fts 虚表随 replacePages/removePdf 自动维护（建表失败=Qt SQLite 无 FTS5 →
    // 功能禁用并记日志，其余功能不受影响）。query 传 fts5 MATCH 语法词（空格=AND）。
    bool fullTextAvailable() const;
    struct FtsHit
    {
        QString path;
        int page = 0;
        QString snippet;
    };
    QVector<FtsHit> ftsSearch(const QString &query, int limit = 20) const;

    // ---- 行框几何（page_blocks：证据卡/批注锚点/视觉行查询的几何底座）----
    // 整份替换（先删该 path 全部旧行再整批插入，同一事务）；pdf_docs 与本表
    // 生命周期锁定同步——三处 pdf_docs 删除点（replacePages 清旧 / pagesFor
    // 过期自删 / removePdf）均级联删除本表，防重解析后新旧行框混在一起。
    bool replacePageBlocks(const QString &pdfPath, qint64 pdfSize, qint64 pdfMtimeMs,
                           const QVector<PdfBox> &boxes);
    // 读取全部行框；文件不存在或指纹不符时作废删除旧行框并返回空表（同 pagesFor 语义）
    QVector<PdfBox> blocksFor(const QString &pdfPath) const;
    // 是否已有与当前文件指纹一致的行框（存量旧解析补齐判定用；只探一行不整读）
    bool hasBlocks(const QString &pdfPath) const;

    // ---- 视频 ↔ PDF 关联（一门课可挂多份讲义/论文）----
    bool link(const QString &videoPath, const QString &pdfPath);
    bool unlink(const QString &videoPath, const QString &pdfPath);
    QStringList pdfsForVideo(const QString &videoPath) const; // 按关联时间先后
    QStringList videosForPdf(const QString &pdfPath) const;   // 反查：哪些视频挂着这份 PDF
    bool isLinked(const QString &videoPath, const QString &pdfPath) const;
    // 全局文献库（文献层列表）：全部已解析 PDF（含无视频挂靠的）——按路径升序
    QStringList allPapers() const;

    // ---- 时刻 ↔ 页码对齐（整份替换某 (视频, PDF) 的区间）----
    bool replaceAlign(const QString &videoPath, const QString &pdfPath,
                      const QVector<PdfAlignRange> &ranges);
    QVector<PdfAlignRange> alignFor(const QString &videoPath, const QString &pdfPath) const;
    bool hasAlign(const QString &videoPath, const QString &pdfPath) const;

    // ---- 清理 ----
    // 移除某视频的全部关联+对齐；随之不再被任何视频引用的 PDF 解析页一并删除
    void removeForVideo(const QString &videoPath);
    // 删除某 PDF 的解析页（重析前清旧/文件已删除时调用）
    void removePdf(const QString &pdfPath);

signals:
    // 关联/对齐变化（videoPath = 关联的视频路径，面板据此刷新）
    void changed(const QString &videoPath);
    // 解析页写入/删除（pdfPath；对齐重算与面板状态列刷新用）
    void pdfChanged(const QString &pdfPath);

private:
    explicit PdfDocStore(QObject *parent = nullptr);
    bool ensureDb() const;
    void ensureFts() const; // FTS5 虚表（懒建；失败=禁用全文检索，只影响该功能）
    void ftsReplacePath(const QString &path, const QVector<PdfPageText> &pages); // 整份重建索引

    mutable bool m_dbOk = false;
    mutable bool m_ftsOk = false;
};

#endif // PDFDOCSTORE_H
