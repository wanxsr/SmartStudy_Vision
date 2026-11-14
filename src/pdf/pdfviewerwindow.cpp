#include "pdfviewerwindow.h"

#include "logger.h"

#include <QCloseEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QSpinBox>
#include <QVBoxLayout>

#ifdef HAVE_QTPDF
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfView>
#endif

namespace {
constexpr int kDefaultWinW = 860;
constexpr int kDefaultWinH = 720;
} // namespace

PdfViewerWindow::PdfViewerWindow(QWidget *parent)
    : QWidget(parent, Qt::Window) // 普通带边框窗口（非模态，与主窗/播放并行）
{
    setWindowTitle(QStringLiteral("讲义 / 论文"));
    resize(kDefaultWinW, kDefaultWinH);

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(4);

    // ---- 顶部工具行：文件名 | 回跳 chip | 页码 label | 跳页框 ----
    auto *top = new QHBoxLayout;
    m_fileLabel = new QLabel(this);
    m_fileLabel->setStyleSheet(QStringLiteral("color:#c8cdd2; font-weight:600;"));
    m_chip = new QLabel(this);
    m_chip->setStyleSheet(
        QStringLiteral("color:#8BC7A0; background:rgba(30,30,30,160); padding:2px 8px;"
                       "border-radius:3px;"));
    m_chip->setTextFormat(Qt::RichText);
    m_chip->setVisible(false); // 无对齐数据时不占位
    m_pageLabel = new QLabel(this);
    m_pageJump = new QSpinBox(this);
    m_pageJump->setPrefix(QStringLiteral("跳至第 "));
    m_pageJump->setSuffix(QStringLiteral(" 页"));
    m_pageJump->setMinimum(1);
    top->addWidget(m_fileLabel, 1);
    top->addWidget(m_chip);
    top->addWidget(m_pageLabel);
    top->addWidget(m_pageJump);
    lay->addLayout(top);

#ifdef HAVE_QTPDF
    m_doc = new QPdfDocument(this);
    m_view = new QPdfView(this);
    m_view->setDocument(m_doc);
    m_view->setPageMode(QPdfView::PageMode::MultiPage);
    m_view->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    m_view->setPageSpacing(6);
    lay->addWidget(m_view, 1);
    // 翻页跟随：刷新页码 label / 跳页框 / 回跳 chip。翻页通知在 pageNavigator
    // （QPdfView 本体没有 pageChanged 信号——6.8.3 实际 API，与文档初稿预期不同）
    connect(m_view->pageNavigator(), &QPdfPageNavigator::currentPageChanged, this,
            [this](int page) {
                m_page = page + 1; // navigator 页号 0-based
                updatePageUi();
            });
#else
    auto *placeholder = new QLabel(
        QStringLiteral("未安装 Qt PDF 组件，无法渲染 PDF。\n"
                       "请在 Qt MaintenanceTool → Additional Libraries 勾选「Qt PDF」后重新编译。"),
        this);
    placeholder->setAlignment(Qt::AlignCenter);
    placeholder->setWordWrap(true);
    lay->addWidget(placeholder, 1);
#endif

    // 跳页框回车 → 定位
    connect(m_pageJump, &QSpinBox::valueChanged, this, [this](int v) {
        if (v == m_page)
            return;
        m_page = v;
#ifdef HAVE_QTPDF
        if (m_view)
            m_view->pageNavigator()->jump(m_page - 1, QPointF(), m_view->zoomFactor());
#endif
        updatePageUi();
    });
    // 回跳 chip：该页对齐起点的视频时刻（QLabel::linkActivated）
    connect(m_chip, &QLabel::linkActivated, this, [this](const QString &) {
        for (const PdfAlignRange &r : m_align) {
            if (r.page == m_page) {
                emit seekRequested(r.startMs);
                return;
            }
        }
    });
}

void PdfViewerWindow::openPdf(const QString &pdfPath, int page)
{
    if (pdfPath.isEmpty())
        return;
#ifdef HAVE_QTPDF
    // 同文件复用窗口不重载（保留滚动/缩放），只做定位
    if (m_pdfPath != pdfPath || m_pageCount <= 0) {
        const auto err = m_doc->load(pdfPath);
        if (err != QPdfDocument::Error::None) {
            QMessageBox::warning(this, QStringLiteral("打不开 PDF"),
                                 QStringLiteral("无法打开「%1」（错误码 %2）")
                                     .arg(QFileInfo(pdfPath).fileName())
                                     .arg(int(err)));
            return;
        }
        m_pdfPath = pdfPath;
        m_pageCount = m_doc->pageCount();
        m_fileLabel->setText(QFileInfo(pdfPath).fileName());
        m_pageJump->setMaximum(m_pageCount);
        m_align.clear(); // 换文件：旧对齐数据失效，等主窗口 setVideoContext 补
        m_videoPath.clear();
        updateChip();
    }
    m_page = qBound(1, page, m_pageCount);
    m_view->pageNavigator()->jump(m_page - 1, QPointF(), m_view->zoomFactor());
    updatePageUi();
    show();
    raise();
    activateWindow();
#else
    Q_UNUSED(page);
    QMessageBox::information(
        this, QStringLiteral("未安装 Qt PDF"),
        QStringLiteral("请在 Qt MaintenanceTool → Additional Libraries 勾选「Qt PDF」后重新编译。"));
#endif
}

void PdfViewerWindow::setVideoContext(const QString &videoPath,
                                      const QVector<PdfAlignRange> &align)
{
    // 不做等值短路（PdfAlignRange 无 operator==）：本函数只在换片/对齐变化时被调，直接应用
    m_videoPath = videoPath;
    m_align = align;
    updateChip();
}

void PdfViewerWindow::closeEvent(QCloseEvent *event)
{
    QWidget::closeEvent(event);
}

void PdfViewerWindow::updatePageUi()
{
    m_pageLabel->setText(QStringLiteral("第 %1 / %2 页").arg(m_page).arg(m_pageCount));
    m_pageJump->blockSignals(true);
    m_pageJump->setValue(m_page);
    m_pageJump->blockSignals(false);
    updateChip();
}

void PdfViewerWindow::updateChip()
{
    qint64 startMs = -1;
    for (const PdfAlignRange &r : m_align) {
        if (r.page == m_page) {
            startMs = r.startMs;
            break;
        }
    }
    if (startMs < 0 || m_videoPath.isEmpty()) {
        m_chip->setVisible(false);
        return;
    }
    const qint64 sec = startMs / 1000;
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    const QString ts = h > 0 ? QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0'))
                                       .arg(s, 2, 10, QLatin1Char('0'))
                             : QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0'))
                                       .arg(s, 2, 10, QLatin1Char('0'));
    m_chip->setText(QStringLiteral("<a href=\"#\" style=\"color:#8BC7A0;\">▶ 视频 %1 起</a>").arg(ts));
    m_chip->setVisible(true);
}
