#include "paperlibrarywidget.h"

#include "historystore.h"
#include "bibexporter.h"
#include "logger.h"

#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QRegularExpression>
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
                // 阅读状态卡（P0a-3）：翻页即写进度；读到最后页置"已读"
                if (!m_openPath.isEmpty() && m_pageCount > 0)
                    HistoryStore::instance().setReadingProgress(
                        m_openPath, m_page >= m_pageCount ? 2 : 1, m_page);
            });
    // ---- 批注 v1（P0a-4，零坐标依赖：引文文本搜索定位，行框高亮留 v1.1）----
    auto *annBox = new QGroupBox(QStringLiteral("批注（引文自动定位到页）"), reader);
    auto *annLay = new QGridLayout(annBox);
    annLay->setContentsMargins(6, 6, 6, 6);
    m_annQuote = new QLineEdit(annBox);
    m_annQuote->setPlaceholderText(QStringLiteral("粘贴/输入该页上的原句（逐字，程序据此定位）"));
    m_annNote = new QLineEdit(annBox);
    m_annNote->setPlaceholderText(QStringLiteral("你的批注（为什么记它）"));
    m_annAddBtn = new QPushButton(QStringLiteral("添加批注"), annBox);
    m_annList = new QListWidget(annBox);
    m_annList->setMaximumHeight(96);
    m_annList->setContextMenuPolicy(Qt::CustomContextMenu);
    m_annList->setToolTip(QStringLiteral("双击跳到该批注所在页；右键删除。定位口径=页级"
                                         "（扫描页无文本层，批注仍保存但无法验证引文）"));
    annLay->addWidget(m_annQuote, 0, 0);
    annLay->addWidget(m_annNote, 0, 1);
    annLay->addWidget(m_annAddBtn, 0, 2);
    annLay->addWidget(m_annList, 1, 0, 1, 3);
    readerLay->addWidget(annBox);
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
    // 批注添加（宁严勿松）：引文必须在该页原文中逐字定位（空白归一）；扫描页无文本层
    // 时如实提示（批注仍可保存但不做引文核验）
    connect(m_annAddBtn, &QPushButton::clicked, this, [this] {
        if (m_openPath.isEmpty() || m_page < 1) {
            QMessageBox::information(this, QStringLiteral("批注"),
                                     QStringLiteral("请先打开一篇文献。"));
            return;
        }
        const QString quote = m_annQuote->text().trimmed();
        if (quote.size() < 4) {
            flashAnnHint(QStringLiteral("引文太短（至少 4 字）"));
            return;
        }
        QString pageText;
        for (const PdfPageText &p : PdfDocStore::instance().pagesFor(m_openPath))
            if (p.page == m_page)
                pageText = p.text;
        static const QRegularExpression wsRe(QStringLiteral("\\s+"));
        QString nq = quote;
        nq.remove(wsRe);
        QString np = pageText;
        np.remove(wsRe);
        const bool scanned = pageText.trimmed().isEmpty();
        if (!scanned && !np.contains(nq, Qt::CaseInsensitive)) {
            flashAnnHint(QStringLiteral("引文未能在第 %1 页原文逐字定位（请核对是否原文）")
                             .arg(m_page));
            return;
        }
        HistoryStore::instance().addPaperAnnotation(m_openPath, m_page, quote,
                                                    m_annNote->text().trimmed());
        m_annQuote->clear();
        m_annNote->clear();
        reloadAnnotations();
    });
    // 批注列表：双击跳页，右键删除
    connect(m_annList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *it) {
        const int page = it->data(Qt::UserRole).toInt();
        if (page >= 1 && m_view)
            m_view->pageNavigator()->jump(page - 1, QPointF(), m_view->zoomFactor());
    });
    connect(m_annList, &QListWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
                QListWidgetItem *it = m_annList->itemAt(pos);
                if (!it)
                    return;
                QMenu menu(m_annList);
                QAction *delAct = menu.addAction(QStringLiteral("删除该批注"));
                QAction *chosen = menu.exec(m_annList->viewport()->mapToGlobal(pos));
                if (chosen != delAct)
                    return;
                HistoryStore::instance().removePaperAnnotation(
                    it->data(Qt::UserRole + 1).toInt());
                reloadAnnotations();
            });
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
        // 文献出口（P0b 收尾）：BibTeX/RIS 从首页文本猜元数据（抽不到的字段不写，
        // 条目 note 指回 PDF 路径便于人工补全——绝不编造）
        menu.addAction(QStringLiteral("整篇翻译（术语表一致）"))->setData(QStringLiteral("translateWhole"));
        menu.addAction(QStringLiteral("整篇翻译（术语表一致）"))->setData(QStringLiteral("translateWhole"));
        menu.addAction(QStringLiteral("导出 BibTeX"))->setData(QStringLiteral("bib"));
        menu.addAction(QStringLiteral("导出 RIS"))->setData(QStringLiteral("ris"));
        menu.addAction(QStringLiteral("移除文献（含解析）"))->setData(QStringLiteral("remove"));
        if (QAction *chosen = menu.exec(m_list->mapToGlobal(pos))) {
            const QString pdf = m_papers.at(row);
            const QString op = chosen->data().toString();
            if (op == QStringLiteral("open"))
                openPaper(row);
            else if (op == QStringLiteral("bib") || op == QStringLiteral("ris")) {
                const QString content =
                    op == QStringLiteral("bib")
                        ? BibExporter::toBibtex(QStringList{ pdf })
                        : BibExporter::toRis(QStringList{ pdf });
                const QString path = QFileDialog::getSaveFileName(
                    this, QStringLiteral("导出"),
                    QFileInfo(pdf).completeBaseName()
                        + (op == QStringLiteral("bib") ? QStringLiteral(".bib")
                                                       : QStringLiteral(".ris")),
                    op == QStringLiteral("bib") ? QStringLiteral("BibTeX (*.bib)")
                                                : QStringLiteral("RIS (*.ris)"));
                if (!path.isEmpty()) {
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(content.toUtf8());
                        Logger::instance().info(QStringLiteral("文献导出（%1）：%2").arg(op, path));
                    }
                }
            } else if (op == QStringLiteral("translateWhole"))
                emit translateWholeRequested(pdf);
            else if (op == QStringLiteral("translateWhole"))
                emit translateWholeRequested(pdf);
            else if (op == QStringLiteral("remove"))
                emit removePaperRequested(pdf); // 三表清理（批注/阅读状态/术语表/图表）在主窗口 purge 侧统一做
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
        // 阅读状态卡（P0a-3）：列表即状态——📖在读·页X / ✅已读 / 未读不标
        const HistoryStore::PaperReading rd = HistoryStore::instance().readingFor(pdf);
        QString badge;
        if (rd.status == 1 && rd.progressPage > 0)
            badge = QStringLiteral(" · 📖在读·页%1").arg(rd.progressPage);
        else if (rd.status == 2)
            badge = QStringLiteral(" · ✅已读");
        auto *item = new QListWidgetItem(QStringLiteral("%1\n  %2 页%3")
                                             .arg(QFileInfo(pdf).fileName(),
                                                  pages > 0 ? QString::number(pages)
                                                            : QStringLiteral("—"),
                                                  badge));
        item->setToolTip(pdf);
        m_list->addItem(item);
    }
}

// ---- 批注 v1 辅助（P0a-4）----

void PaperLibraryWidget::reloadAnnotations()
{
    m_annList->clear();
    if (m_openPath.isEmpty())
        return;
    const auto list = HistoryStore::instance().annotationsFor(m_openPath);
    for (const auto &a : list) {
        auto *it = new QListWidgetItem(
            QStringLiteral("第%1页  \"%2\"  — %3").arg(a.page).arg(a.quote, a.note),
            m_annList);
        it->setData(Qt::UserRole, a.page);   // 双击跳页
        it->setData(Qt::UserRole + 1, a.id); // 右键删除
        it->setToolTip(it->text());
    }
}

void PaperLibraryWidget::flashAnnHint(const QString &msg)
{
    QMessageBox::information(this, QStringLiteral("批注"), msg);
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
    reloadAnnotations(); // 批注列表随文献切换重读
    // 阅读状态卡（P0a-3）：打开即置"在读"（上次进度由状态卡在列表展示，续读靠用户自翻）
    HistoryStore::instance().setReadingProgress(pdf, 1, 1);
    rebuild(); // 列表状态徽标刷新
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
