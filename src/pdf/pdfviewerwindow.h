// ===== PDF 查看器窗口（非模态独立窗，与播放并行使用）：QPdfView 版式渲染 + 页码跳转
//        + 每页"视频 X:XX 起"回跳 chip（数据来自 pdf_align 对齐区间，点击跳播放器）。
//        ⚠ HAVE_QTPDF 才有渲染实体；未装组件时 openPdf 弹提示（主窗口代码无须条件编译）。
//        ⚠ QPdfView API 核对点：setPageMode/zoomFactor/pageNavigator 若与安装版本
//        签名有出入，只改本文件。
#ifndef PDFVIEWERWINDOW_H
#define PDFVIEWERWINDOW_H

#include <QString>
#include <QVector>
#include <QWidget>

#include "pdfdocstore.h" // PdfAlignRange

class QLabel;
class QSpinBox;
class QPdfDocument;
class QPdfView;

class PdfViewerWindow : public QWidget
{
    Q_OBJECT
public:
    explicit PdfViewerWindow(QWidget *parent = nullptr);

    // 打开（或复用本窗重定位到）指定 PDF 的指定页
    void openPdf(const QString &pdfPath, int page);
    // 回跳数据：当前视频与该 PDF 的对齐区间（换视频/重对齐时主窗口刷新）
    void setVideoContext(const QString &videoPath, const QVector<PdfAlignRange> &align);
    QString pdfPath() const { return m_pdfPath; } // 当前打开的 PDF（主窗口换片联动用）

signals:
    void seekRequested(qint64 ms); // chip 点击 → 播放器跳转

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void updatePageUi(); // 按 m_page 刷新页码 label / 跳页框
    void updateChip();   // 按当前页刷新"视频 X:XX 起"回跳 chip（无对齐则隐藏）

    QPdfDocument *m_doc = nullptr;
    QPdfView *m_view = nullptr;
    QLabel *m_fileLabel = nullptr;
    QLabel *m_pageLabel = nullptr;
    QSpinBox *m_pageJump = nullptr;
    QLabel *m_chip = nullptr; // "▶ 视频 X:XX 起"（该页对齐起点；无对齐时隐藏）
    QString m_pdfPath;
    QString m_videoPath;
    QVector<PdfAlignRange> m_align;
    int m_page = 1;    // 1-based 当前页（与 PdfPageText.page 口径一致）
    int m_pageCount = 0;
};

#endif // PDFVIEWERWINDOW_H
