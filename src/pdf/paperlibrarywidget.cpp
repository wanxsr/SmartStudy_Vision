#include "paperlibrarywidget.h"

#include "historystore.h"
#include "bibexporter.h"
#include "logger.h"

#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QApplication>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusTipEvent>
#include <QToolButton>
#include <QVBoxLayout>

#ifdef HAVE_QTPDF
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfView>
#endif

// bboxJson（[[x1,y1,x2,y2,…]] 页点坐标多边形）→ 包围矩形；解析失败返回无效矩形。
// 注意不能用 QRectF::united 逐点并：0×0 的点矩形是 null 矩形，united() 对 null
// 参数直接返回另一操作数（永不增长）——实测结果只剩最后一个角点，全部命中失败。
static QRectF bboxRectOf(const QString &bboxJson)
{
    const QJsonDocument doc = QJsonDocument::fromJson(bboxJson.toUtf8());
    const QJsonArray outer = doc.array();
    if (outer.isEmpty())
        return QRectF();
    const QJsonArray ptsArr = outer.at(0).toArray();
    double minX = 0, minY = 0, maxX = 0, maxY = 0;
    bool any = false;
    for (int i = 0; i + 1 < ptsArr.size(); i += 2) {
        const double x = ptsArr.at(i).toDouble();
        const double y = ptsArr.at(i + 1).toDouble();
        if (!any) {
            minX = maxX = x;
            minY = maxY = y;
            any = true;
        } else {
            minX = qMin(minX, x);
            minY = qMin(minY, y);
            maxX = qMax(maxX, x);
            maxY = qMax(maxY, y);
        }
    }
    if (!any)
        return QRectF();
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY));
}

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
    // ---- 批注 v2（2026-11-16 交互改版）：不再底端占位——「✏ 批注」开模式，
    // 点击页面文字行自动取该行原文+行框位置，弹小输入框收批注内容；「批注 N」
    // 钮弹出跳转/删除菜单（原列表行的两个动作收编于此）
    m_annModeBtn = new QToolButton(reader);
    m_annModeBtn->setText(QStringLiteral("✏ 批注"));
    m_annModeBtn->setCheckable(true);
    m_annModeBtn->setToolTip(QStringLiteral("批注模式：开启后点击页面文字，自动取该行原文与位置"
                                            "，输入批注即可；再点一次退出模式"));
    readerTop->addWidget(m_annModeBtn);
    m_annListBtn = new QPushButton(QStringLiteral("批注 0"), reader);
    m_annListBtn->setToolTip(QStringLiteral("查看已有批注：点击条目跳到所在页，可在此删除"));
    readerTop->addWidget(m_annListBtn);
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
    // 批注模式视口点击拦截（filter 先于 QPdfView 自身处理，命中即消费——模式内
    // 点击文字不会误触发链接跳转）
    m_view->viewport()->installEventFilter(this);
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
    // 批注模式开关：开启即进入"点文字=批注"状态（点击拦截在 eventFilter），
    // 状态经 QStatusTipEvent 上抛主窗口状态栏
    connect(m_annModeBtn, &QToolButton::toggled, this, [this](bool on) {
        QStatusTipEvent tip(on
                                ? QStringLiteral("批注模式已开启：点击页面文字行即可添加批注")
                                : QStringLiteral("已退出批注模式"));
        QApplication::sendEvent(this, &tip);
    });
    // 「批注 N」：跳转/删除菜单（原列表行的双击跳页/右键删除收编于此）
    connect(m_annListBtn, &QPushButton::clicked, this,
            &PaperLibraryWidget::showAnnotationMenu);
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

// ---- 批注 v2 辅助（2026-11-16 点击行框交互）----

// 「批注 N」钮：文案随当前文献的批注数刷新（切文献/保存/删除后调用）
void PaperLibraryWidget::refreshAnnButton()
{
    const int n = m_openPath.isEmpty()
                      ? 0
                      : HistoryStore::instance().annotationsFor(m_openPath).size();
    m_annListBtn->setText(QStringLiteral("批注 %1").arg(n));
}

// 「批注 N」菜单：条目点击=跳到所在页；「🗑 删除批注…」子菜单逐条删
void PaperLibraryWidget::showAnnotationMenu()
{
    if (m_openPath.isEmpty())
        return;
    const auto list = HistoryStore::instance().annotationsFor(m_openPath);
    QMenu menu(this);
    if (list.isEmpty()) {
        QAction *empty = menu.addAction(QStringLiteral("（还没有批注：开「✏ 批注」后点页面文字）"));
        empty->setEnabled(false);
    } else {
        for (const auto &a : list) {
            const QString quote = a.quote.isEmpty()
                                      ? QStringLiteral("（无文字层）")
                                      : (a.quote.left(40) + (a.quote.size() > 40
                                                                 ? QStringLiteral("…")
                                                                 : QString()));
            const QString note = a.note.left(30) + (a.note.size() > 30
                                                        ? QStringLiteral("…")
                                                        : QString());
            const QString label = QStringLiteral("第%1页 \"%2\"%3%4")
                                      .arg(QString::number(a.page), quote,
                                           note.isEmpty() ? QString()
                                                          : QStringLiteral(" — "),
                                           note);
            QAction *act = menu.addAction(label);
            const int page = a.page;
            connect(act, &QAction::triggered, this, [this, page] {
                if (m_view)
                    m_view->pageNavigator()->jump(page - 1, QPointF(),
                                                  m_view->zoomFactor());
            });
        }
        QMenu *delMenu = menu.addMenu(QStringLiteral("🗑 删除批注…"));
        for (const auto &a : list) {
            const QString label = QStringLiteral("第%1页 \"%2\"")
                                      .arg(QString::number(a.page),
                                           a.quote.left(36)
                                               + (a.quote.size() > 36
                                                      ? QStringLiteral("…")
                                                      : QString()));
            QAction *act = delMenu->addAction(label);
            const int id = a.id;
            connect(act, &QAction::triggered, this, [this, id] {
                HistoryStore::instance().removePaperAnnotation(id);
                refreshAnnButton(); // 计数与列表同步收缩
            });
        }
    }
    menu.exec(QCursor::pos());
}

// 批注模式：视口点击 → 命中行框 → 弹批注输入（引文=该行原文，位置=行框几何）
void PaperLibraryWidget::addAnnotationAtClick(const QPointF &viewportPos)
{
    int page = -1; // 0 基
    QPointF pt;    // 页点坐标（原点左上，与 page_blocks bboxJson 同系）
    if (!pagePointAtViewport(viewportPos, &page, &pt)) {
        QStatusTipEvent tip(QStringLiteral("点击处不在页面内"));
        QApplication::sendEvent(this, &tip);
        return;
    }
    // 行框命中：取含点且面积最小的框（行距/空白处点不中任何框 → 如实提示）
    const QVector<PdfBox> boxes = PdfDocStore::instance().blocksFor(m_openPath);
    const PdfBox *hit = nullptr;
    qreal hitArea = 0;
    for (const PdfBox &b : boxes) {
        if (b.page != page + 1 || b.blockKind == QLatin1String("scan_empty"))
            continue;
        const QRectF r = bboxRectOf(b.bboxJson);
        if (!r.isValid() || !r.contains(pt))
            continue;
        const qreal area = r.width() * r.height();
        if (!hit || area < hitArea) {
            hit = &b;
            hitArea = area;
        }
    }
    if (!hit) {
        QStatusTipEvent tip(QStringLiteral("点击处没有文字（行距/空白/图片区域）"));
        QApplication::sendEvent(this, &tip);
        return;
    }
    // 引文预览进输入框标题（扫描页/降级行如实说明：批注只锚定页码与位置）
    const bool hasText = !hit->lineText.trimmed().isEmpty();
    const QString label =
        hasText
            ? QStringLiteral("<b>第 %1 页</b> · 引文：<i>“%2”</i><br>批注内容：")
                  .arg(page + 1)
                  .arg(hit->lineText.left(120).toHtmlEscaped())
            : QStringLiteral("<b>第 %1 页</b> · 该处无文字层（扫描/图形区），批注只锚定位置"
                             "<br>批注内容：")
                  .arg(page + 1);
    bool ok = false;
    const QString note =
        QInputDialog::getMultiLineText(this, QStringLiteral("添加批注"), label,
                                       QString(), &ok)
            .trimmed();
    if (!ok)
        return;
    HistoryStore::instance().addPaperAnnotation(m_openPath, page + 1,
                                                hit->lineText.trimmed(), note,
                                                hit->bboxJson);
    refreshAnnButton();
    QStatusTipEvent tip(QStringLiteral("已添加批注（第 %1 页）").arg(page + 1));
    QApplication::sendEvent(this, &tip);
}

// 视口坐标 →（页号 0 基, 页点坐标）。仅支持本阅读器固定使用的 FitToWidth + MultiPage。
// 几何公式逐行复刻 Qt 6.8.3 QPdfView 布局（calculateDocumentLayout），并已用探针
// 双滚动条范围联立实证（预测 totalW/totalH 与 vbar/hbar 的 maximum+视口尺寸完全一致）。
// 两个已知 Qt 坑：①布局更新后 vbar 的 VALUE 不会重锚到页面顶（jump 后读到的是旧
// 布局遗留值，勿拿它当几何真值）；②QPdfView 自身 mouseMove 的映射没加滚动偏移
//（其缺陷）——这里必须补 scrollbar value 才是真位置。
bool PaperLibraryWidget::pagePointAtViewport(const QPointF &viewportPos, int *page,
                                             QPointF *pt) const
{
#ifdef HAVE_QTPDF
    if (!m_view || !m_doc || m_pageCount <= 0 || m_openPath.isEmpty())
        return false;
    if (m_view->zoomMode() != QPdfView::ZoomMode::FitToWidth
        || m_view->pageMode() != QPdfView::PageMode::MultiPage)
        return false;
    const QMargins mg = m_view->documentMargins();
    const int spacing = m_view->pageSpacing();
    const int vw = m_view->viewport()->width();
    const int availW = vw - mg.left() - mg.right();
    if (availW <= 0)
        return false;
    // QPdfViewPrivate 的 screen 分辨率（源码同式：主屏逻辑 DPI / 72）
    const qreal res =
        QGuiApplication::primaryScreen()
            ? QGuiApplication::primaryScreen()->logicalDotsPerInch() / 72.0
            : 1.0;
    // 布局坐标 = 视口坐标 + 滚动偏移（painter.translate(-viewport.topLeft()) 的逆变换）
    const QPointF lp(viewportPos.x() + m_view->horizontalScrollBar()->value(),
                     viewportPos.y() + m_view->verticalScrollBar()->value());
    // 第一遍：每页像素尺寸（同源码：pts*res 截断到 QSize，再乘 scale 取整）
    QVector<QSize> sizes(m_pageCount);
    int totalW = 0;
    for (int p = 0; p < m_pageCount; ++p) {
        const QSize ps = (m_doc->pagePointSize(p) * res).toSize();
        if (ps.width() <= 0)
            return false;
        const qreal pageScale = qreal(availW) / qreal(ps.width());
        sizes[p] = QSizeF(ps.width() * pageScale, ps.height() * pageScale).toSize();
        totalW = qMax(totalW, sizes[p].width());
    }
    totalW += mg.left() + mg.right();
    // 第二遍：页面定位（水平居中 + 纵向堆叠），命中即换算页点
    int pageY = mg.top();
    for (int p = 0; p < m_pageCount; ++p) {
        const QSize &ps = sizes[p];
        const int pageX = (qMax(totalW, vw) - ps.width()) / 2;
        if (QRect(QPoint(pageX, pageY), ps).contains(lp.toPoint())) {
            const QSizeF pts = m_doc->pagePointSize(p);
            const QPointF rel = lp - QPointF(pageX, pageY);
            *pt = QPointF(rel.x() * pts.width() / qMax(1, ps.width()),
                          rel.y() * pts.height() / qMax(1, ps.height()));
            *page = p;
            return true;
        }
        pageY += ps.height() + spacing;
    }
#endif
    Q_UNUSED(viewportPos);
    Q_UNUSED(page);
    Q_UNUSED(pt);
    return false;
}

// 批注模式：视口点击拦截（filter 先于 QPdfView 自身 mouseRelease，命中即消费——
// 模式内点文字不会误触发链接跳转；非批注模式/非本视口一概放行）
bool PaperLibraryWidget::eventFilter(QObject *watched, QEvent *event)
{
#ifdef HAVE_QTPDF
    if (watched == m_view->viewport() && m_annModeBtn && m_annModeBtn->isChecked()
        && event->type() == QEvent::MouseButtonRelease) {
        auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton) {
            addAnnotationAtClick(me->position());
            return true; // 消费：批注模式下点击不再走 QPdfView 的链接/选择逻辑
        }
    }
#endif
    return QWidget::eventFilter(watched, event);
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
    refreshAnnButton(); // 批注计数随文献切换重读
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
    // 批注钮随文献启停：模式开关只对打开的文献有意义；列表钮有批注可看就可用
    m_annModeBtn->setEnabled(hasDoc);
    m_annListBtn->setEnabled(hasDoc);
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
