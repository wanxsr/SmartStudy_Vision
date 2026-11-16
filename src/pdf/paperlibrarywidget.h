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
class QToolButton;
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
    void refreshAnnButton(); // 「批注 N」钮计数刷新（保存/删除/切文献后）
    void showAnnotationMenu();               // 「批注 N」钮 → 跳转/删除菜单
    void addAnnotationAtClick(const QPointF &viewportPos); // 批注模式：点击行框取内容+位置
    // 视口坐标 → （页号 0 基, 页点坐标）——复刻 Qt 6.8.3 QPdfView 布局几何
    //（FitToWidth/MultiPage 专用，含滚动偏移；QPdfView 自身鼠标映射忽略滚动属其缺陷，勿参照）
    bool pagePointAtViewport(const QPointF &viewportPos, int *page, QPointF *pt) const;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override; // 批注模式视口点击拦截

    QLineEdit *m_search = nullptr;
    QPushButton *m_addBtn = nullptr;
    QPushButton *m_webBtn = nullptr;
    QPushButton *m_reviewBtn = nullptr; // 多篇综述（2~8 篇多选跨篇综述）
    QToolButton *m_annModeBtn = nullptr; // 「✏ 批注」模式开关（开启后点文字即批注）
    QPushButton *m_annListBtn = nullptr; // 「批注 N」列表钮（跳转/删除菜单）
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
