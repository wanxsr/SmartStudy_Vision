#include "paperlibrarywidget.h"

#include "logger.h"

#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QVBoxLayout>

#ifdef HAVE_QTPDF
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfView>
#endif

PaperLibraryWidget::PaperLibraryWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    // ---- 工具行：搜索 + 添加 PDF + 联网检索 ----
    auto *top = new QHBoxLayout;
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(QStringLiteral("搜索我的文献…"));
    m_search->setClearButtonEnabled(true);
    m_addBtn = new QPushButton(QStringLiteral("添加 PDF…"), this);
    m_addBtn->setToolTip(QStringLiteral("导入文献到全局文献库（自动解析入库）"));
    m_webBtn = new QPushButton(QStringLiteral("🌐 联网检索"), this);
    m_webBtn->setToolTip(QStringLiteral("打开 AI 助手检索 arXiv / Semantic Scholar 文献"));
    m_reviewBtn = new QPushButton(QStringLiteral("多篇综述"), this);
    m_reviewBtn->setToolTip(QStringLiteral("按住 Ctrl 选 2~8 篇文献后点此：生成跨篇对比矩阵与综述文档（[论文N] 引用可对照）"));
    top->addWidget(m_search, 1);
    top->addWidget(m_addBtn);
    top->addWidget(m_webBtn);
    top->addWidget(m_reviewBtn);
    lay->addLayout(top);

    // ---- 主体：左列表 / 右内嵌阅读器 ----
    auto *split = new QSplitter(Qt::Horizontal, this);
    m_list = new QListWidget(split);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection); // 多篇综述的 N 篇多选
    split->addWidget(m_list);

    auto *reader = new QWidget(split);
    auto *readerLay = new QVBoxLayout(reader);
    readerLay->setContentsMargins(0, 0, 0, 0);
    readerLay->setSpacing(4);
    auto *readerTop = new QHBoxLayout;
    m_pageLabel = new QLabel(reader);
    m_pageLabel->setStyleSheet(QStringLiteral("color:#c8cdd2;"));
    m_chip = new QLabel(reader);
    m_chip->setTextFormat(Qt::RichText);
    m_chip->setStyleSheet(QStringLiteral("color:#8BC7A0; background:rgba(30,30,30,160);"
                                         " padding:2px 8px; border-radius:3px;"));
    m_chip->setVisible(false);
    m_pageJump = new QSpinBox(reader);
    m_pageJump->setPrefix(QStringLiteral("第 "));
    m_pageJump->setSuffix(QStringLiteral(" 页"));
    m_pageJump->setMinimum(1);
    readerTop->addWidget(m_pageLabel);
    readerTop->addWidget(m_chip);
    readerTop->addStretch();
    readerTop->addWidget(m_pageJump);
    readerLay->addLayout(readerTop);
#ifdef HAVE_QTPDF
    m_doc = new QPdfDocument(this);
    m_view = new QPdfView(reader);
    m_view->setDocument(m_doc);
    m_view->setPageMode(QPdfView::PageMode::MultiPage);
    m_view->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    m_view->setPageSpacing(6);
    readerLay->addWidget(m_view, 1);
    // 翻页跟随（QPdfView 无 pageChanged 信号——通知在 pageNavigator，页号 0-based）
    connect(m_view->pageNavigator(), &QPdfPageNavigator::currentPageChanged, this,
            [this](int page) {
                m_page = page + 1;
                updatePageUi();
            });
#else
    m_placeholder = new QLabel(
        QStringLiteral("未安装 Qt PDF 组件，无法在此预览。\n"
                       "请在 Qt MaintenanceTool → Additional Libraries 勾选「Qt PDF」后重新编译。"),
        reader);
    m_placeholder->setAlignment(Qt::AlignCenter);
    m_placeholder->setWordWrap(true);
    readerLay->addWidget(m_placeholder, 1);
#endif
    split->addWidget(reader);
    split->setSizes({ 280, 640 });
    lay->addWidget(split, 1);
    updatePageUi(); // 初始无文献：页导航禁用 +「未打开文献」占位（m_pageCount=0）

    // ---- 行为 ----
    connect(m_addBtn, &QPushButton::clicked, this, &PaperLibraryWidget::addPapersRequested);
    connect(m_webBtn, &QPushButton::clicked, this, &PaperLibraryWidget::webSearchRequested);
    connect(m_reviewBtn, &QPushButton::clicked, this, [this] {
        QStringList paths;
        for (const QListWidgetItem *it : m_list->selectedItems()) {
            if (it->data(Qt::UserRole).isValid())
                paths << it->data(Qt::UserRole).toString();
        }
        if (paths.size() < 2) {
            QMessageBox::information(this, QStringLiteral("多篇综述"),
                                     QStringLiteral("请先按住 Ctrl 选中 2~8 篇文献（列表多选），再点「多篇综述」。"));
            return;
        }
        emit reviewRequested(paths);
    });
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &) { rebuild(); });
    connect(m_list, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem *item) { openPaper(m_list->row(item)); });
    connect(m_list, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const int row = m_list->itemAt(pos) ? m_list->row(m_list->itemAt(pos)) : -1;
        if (row < 0 || row >= m_papers.size())
            return;
        m_list->setCurrentRow(row);
        QMenu menu(m_list);
        menu.addAction(QStringLiteral("打开"))->setData(QStringLiteral("open"));
        menu.addAction(QStringLiteral("移除文献（含解析）"))->setData(QStringLiteral("remove"));
        if (QAction *chosen = menu.exec(m_list->mapToGlobal(pos))) {
            const QString pdf = m_papers.at(row);
            if (chosen->data().toString() == QStringLiteral("open"))
                openPaper(row);
            else if (chosen->data().toString() == QStringLiteral("remove"))
                emit removePaperRequested(pdf);
        }
    });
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
    connect(m_chip, &QLabel::linkActivated, this, [this](const QString &) {
        for (const PdfAlignRange &r : m_align) {
            if (r.page == m_page) {
                emit seekRequested(r.startMs);
                return;
            }
        }
    });

    // 数据源驱动刷新：解析页写入/作废（pdfChanged）→ 列表页数与状态更新
    connect(&PdfDocStore::instance(), &PdfDocStore::pdfChanged, this, [this](const QString &) {
        rebuild();
    });
    rebuild();
}

void PaperLibraryWidget::rebuild()
{
    const QString needle = m_search->text().trimmed();
    m_papers = PdfDocStore::instance().allPapers();
    m_list->clear();
    for (const QString &pdf : m_papers) {
        if (!needle.isEmpty() && !QFileInfo(pdf).fileName().contains(needle, Qt::CaseInsensitive))
            continue;
        const int pages = PdfDocStore::instance().pageCountFor(pdf); // 只读计数（防误删，审计修）
        auto *item = new QListWidgetItem(QStringLiteral("%1\n  %2 页")
                                             .arg(QFileInfo(pdf).fileName(),
                                                  pages > 0 ? QString::number(pages)
                                                            : QStringLiteral("—")));
        item->setToolTip(pdf);
        m_list->addItem(item);
    }
}

void PaperLibraryWidget::openPaper(int row)
{
    if (row < 0 || row >= m_papers.size())
        return;
    const QString pdf = m_papers.at(row);
#ifdef HAVE_QTPDF
    const auto err = m_doc->load(pdf);
    if (err != QPdfDocument::Error::None) {
        QMessageBox::warning(this, QStringLiteral("打不开 PDF"),
                             QStringLiteral("无法打开「%1」（错误码 %2）")
                                 .arg(QFileInfo(pdf).fileName())
                                 .arg(int(err)));
        return;
    }
    m_openPath = pdf;
    m_pageCount = m_doc->pageCount();
    m_pageJump->setMaximum(m_pageCount);
    m_page = 1;
    m_view->pageNavigator()->jump(0, QPointF(), m_view->zoomFactor());
    updatePageUi();
#else
    Q_UNUSED(pdf);
    QMessageBox::information(this, QStringLiteral("未安装 Qt PDF"),
                             QStringLiteral("请在 Qt MaintenanceTool → Additional Libraries "
                                            "勾选「Qt PDF」后重新编译。"));
#endif
}

void PaperLibraryWidget::setAlignContext(const QString &videoPath, const QString &pdfPath,
                                         const QVector<PdfAlignRange> &align)
{
    m_videoPath = videoPath;
    m_align = (pdfPath == m_openPath) ? align : QVector<PdfAlignRange>();
    updatePageUi();
}

void PaperLibraryWidget::updatePageUi()
{
    // 无文献打开（或文档 0 页）：导航整体禁用 + 文案如实，页码框不可点（2026-11-14 用户反馈）
    const bool hasDoc = m_pageCount > 0;
    m_pageLabel->setText(hasDoc ? QStringLiteral("第 %1 / %2 页").arg(m_page).arg(m_pageCount)
                                : QStringLiteral("未打开文献"));
    m_pageJump->setEnabled(hasDoc);
    m_pageJump->blockSignals(true);
    m_pageJump->setValue(hasDoc ? m_page : 1);
    m_pageJump->blockSignals(false);
    qint64 startMs = -1;
    for (const PdfAlignRange &r : m_align) {
        if (r.page == m_page) {
            startMs = r.startMs;
            break;
        }
    }
    if (startMs < 0 || m_videoPath.isEmpty() || m_openPath.isEmpty()) {
        m_chip->setVisible(false);
        return;
    }
    const qint64 sec = startMs / 1000;
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    const QString ts = h > 0
                           ? QStringLiteral("%1:%2:%3")
                                 .arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'))
                           : QStringLiteral("%1:%2")
                                 .arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    m_chip->setText(QStringLiteral("<a href=\"#\" style=\"color:#8BC7A0;\">▶ 视频 %1 起</a>").arg(ts));
    m_chip->setVisible(true);
}
