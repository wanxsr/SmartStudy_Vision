// ===== 文献层页（双层工作区的 📄 文献层）：全局文献库列表 + 内嵌 PDF 阅读器 + 搜索。
//        文献是全局资产：列表列全部已解析文献（含无视频挂靠的），双击即读；
//        联动 chip：传入视频对齐区间后，本页可一键跳回视频对应时刻（跨层锚点）。
//        添加/解析走主窗口（addPapersRequested → 文件对话框 + 全局解析入队）。
#ifndef PAPERLIBRARYWIDGET_H
#define PAPERLIBRARYWIDGET_H

#include <QStringList>
#include <QWidget>

#include "pdfdocstore.h" // PdfAlignRange

class QLineEdit;
class QListWidget;
class QLabel;
class QPushButton;
class QSpinBox;
class QPdfDocument;
class QPdfView;

class PaperLibraryWidget : public QWidget
{
    Q_OBJECT
public:
    explicit PaperLibraryWidget(QWidget *parent = nullptr);

    // 联动数据：当前视频与某篇文献的对齐区间（翻页 chip 的回跳依据；换片/重对齐时刷新）
    void setAlignContext(const QString &videoPath, const QString &pdfPath,
                         const QVector<PdfAlignRange> &align);
    QString openPdfPath() const { return m_openPath; } // 当前内嵌阅读器打开的文献（主窗口联动用）
    int currentPage() const { return m_page; }         // 当前阅读页（1-based；翻译/速读定位用）

signals:
    void addPapersRequested();                 // 「添加 PDF…」→ 主窗口选文件+全局解析入队
    void webSearchRequested();                 // 「联网检索」→ 主窗口打开 AI 助手
    void seekRequested(qint64 ms);             // chip 点击 → 视频层 seek
    void removePaperRequested(const QString &pdfPath); // 右键移除（含解析页）
    void reviewRequested(const QStringList &pdfPaths); // 「多篇综述」→ 主窗口跨篇综述（2~8 篇）
    void translateWholeRequested(const QString &pdfPath); // 「整篇翻译」→ 主窗口入队（P1）

private:
    void rebuild();          // 从 PdfDocStore::allPapers 重读列表
    void openPaper(int row); // 载入内嵌阅读器
    void updatePageUi();     // 页码 label / 跳页框 / 回跳 chip
    void reloadAnnotations(); // 批注列表重读（P0a-4）
    void flashAnnHint(const QString &msg); // 批注错误提示（引文未定位等）

    QLineEdit *m_search = nullptr;
    QPushButton *m_addBtn = nullptr;
    QPushButton *m_webBtn = nullptr;
    QPushButton *m_reviewBtn = nullptr; // 多篇综述（2~8 篇多选跨篇综述）
    QLineEdit *m_annQuote = nullptr;    // 批注引文（逐字定位用）
    QLineEdit *m_annNote = nullptr;     // 批注笔记
    QPushButton *m_annAddBtn = nullptr;
    QListWidget *m_annList = nullptr;
    QListWidget *m_list = nullptr;
    QStringList m_papers; // 全局文献路径表（列表行映射）
    QLabel *m_pageLabel = nullptr;
    QSpinBox *m_pageJump = nullptr;
    QLabel *m_chip = nullptr; // "▶ 视频 X:XX 起"（有对齐且打开对应文献时显示）
    QPdfDocument *m_doc = nullptr;
    QPdfView *m_view = nullptr;
    QLabel *m_placeholder = nullptr; // 未装 QtPdf 时的占位
    QString m_openPath;              // 内嵌阅读器当前文献
    QString m_videoPath;             // 联动视频（对齐上下文）
    QVector<PdfAlignRange> m_align;
    int m_page = 1;
    int m_pageCount = 0;
};

#endif // PAPERLIBRARYWIDGET_H
