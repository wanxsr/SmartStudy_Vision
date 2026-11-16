#include "knowledgelibrarywidget.h"

#include "documentstore.h"
#include "docexporter.h"
#include "framegrabber.h"
#include "logger.h"
#include "mdrender.h"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QTextBrowser>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

namespace {

// 类型 → 中文徽章（与 DocumentStore 头注释的 type 取值一一对应）
QString typeLabel(const QString &type)
{
    if (type == QLatin1String("summary"))
        return QStringLiteral("总结");
    if (type == QLatin1String("card"))
        return QStringLiteral("知识卡片");
    if (type == QLatin1String("qa_note"))
        return QStringLiteral("问答笔记");
    if (type == QLatin1String("point_index"))
        return QStringLiteral("知识点");
    if (type == QLatin1String("mindmap"))
        return QStringLiteral("知识地图");
    if (type == QLatin1String("keyframes"))
        return QStringLiteral("关键画面");
    if (type == QLatin1String("quiz"))
        return QStringLiteral("自测题");
    if (type == QLatin1String("literature"))
        return QStringLiteral("文献点评");
    if (type == QLatin1String("comparison"))
        return QStringLiteral("文献对比");
    return type;
}

} // namespace

KnowledgeLibraryWidget::KnowledgeLibraryWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    // ---- 主体：左列表 / 右文档视图。两列头行固定等高(30px)——内框平齐（用户定案）----
    auto *split = new QSplitter(Qt::Horizontal, this);

    // 左列：搜索+筛选头行（与右列头行同高）→ 文档列表
    auto *left = new QWidget(split);
    auto *leftLay = new QVBoxLayout(left);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(4);
    auto *leftHeadWrap = new QWidget(left);
    leftHeadWrap->setFixedHeight(30); // 与右列头行等高——内框平齐
    auto *leftHead = new QHBoxLayout(leftHeadWrap);
    leftHead->setContentsMargins(0, 0, 0, 0);
    leftHead->setSpacing(4);
    m_search = new QLineEdit(leftHeadWrap);
    m_search->setPlaceholderText(QStringLiteral("搜索文档标题…"));
    m_search->setClearButtonEnabled(true);
    m_typeFilter = new QComboBox(leftHeadWrap);
    m_typeFilter->addItem(QStringLiteral("全部"));
    for (const QString &t :
         { QStringLiteral("summary"), QStringLiteral("card"), QStringLiteral("qa_note"),
           QStringLiteral("point_index"), QStringLiteral("mindmap"),
           QStringLiteral("keyframes"), QStringLiteral("quiz"),
           QStringLiteral("literature"), QStringLiteral("comparison") })
        m_typeFilter->addItem(typeLabel(t), t); // data 存原始 type，显示中文
    m_typeFilter->setStyleSheet(QStringLiteral("QComboBox { font-size:11px; }"));
    leftHead->addWidget(m_search, 1);
    leftHead->addWidget(m_typeFilter);
    leftLay->addWidget(leftHeadWrap);
    m_list = new QListWidget(left);
    m_list->setWordWrap(true);
    leftLay->addWidget(m_list, 1);
    split->addWidget(left);

    // 右列：标题+元信息+操作钮 头行（同 30px）→ 渲染视图
    auto *right = new QWidget(split);
    auto *rightLay = new QVBoxLayout(right);
    rightLay->setContentsMargins(0, 0, 0, 0);
    rightLay->setSpacing(4);
    auto *rightHeadWrap = new QWidget(right);
    rightHeadWrap->setFixedHeight(30); // 与左列头行等高——内框平齐
    auto *rightHead = new QHBoxLayout(rightHeadWrap);
    rightHead->setContentsMargins(0, 0, 0, 0);
    rightHead->setSpacing(4);
    m_title = new QLabel(QStringLiteral("选择左侧文档查看"), rightHeadWrap);
    m_title->setStyleSheet(QStringLiteral("font-weight:600; color:#c8cdd2;"));
    m_meta = new QLabel(rightHeadWrap);
    m_meta->setStyleSheet(QStringLiteral("color:#9E9E9E; font-size:11px;"));
    const QString smallBtnCss = QStringLiteral(
        "QPushButton { padding:2px 8px; font-size:11px; }");
    m_regenBtn = new QPushButton(QStringLiteral("再生成"), rightHeadWrap);
    m_exportBtn = new QPushButton(QStringLiteral("导出"), rightHeadWrap);
    m_removeBtn = new QPushButton(QStringLiteral("删除"), rightHeadWrap);
    for (QPushButton *b : { m_regenBtn, m_exportBtn, m_removeBtn }) {
        b->setStyleSheet(smallBtnCss);
        b->setFixedHeight(24);
        rightHead->addWidget(b);
    }
    rightHead->addWidget(m_meta, 0, Qt::AlignRight);
    m_meta->setVisible(false); // 元信息仅在选中后显示（标题行放不下时省略）
    rightHead->insertWidget(0, m_title, 1);
    m_view = new QTextBrowser(right);
    m_view->setOpenLinks(false);
    rightLay->addLayout(rightHead);
    rightLay->addWidget(m_view, 1);
    split->addWidget(right);
    split->setSizes({ 260, 520 });
    lay->addWidget(split, 1);

    // ---- 行为接线 ----
    connect(m_typeFilter, &QComboBox::currentIndexChanged, this, [this](int) { rebuild(); });
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &) { rebuild(); });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < m_docs.size())
            showDocument(m_docs.at(row).id);
    });
    connect(m_regenBtn, &QPushButton::clicked, this, [this] {
        const int id = currentDocumentId();
        if (id <= 0)
            return;
        const KnowledgeDocument d = DocumentStore::instance().documentById(id);
        emit regenerateRequested(d.type, d.sourcePath);
    });
    connect(m_removeBtn, &QPushButton::clicked, this, [this] {
        const int id = currentDocumentId();
        if (id <= 0)
            return;
        const KnowledgeDocument d = DocumentStore::instance().documentById(id);
        if (QMessageBox::question(this, QStringLiteral("删除文档"),
                                  QStringLiteral("删除「%1」？该操作不可恢复。").arg(d.title),
                                  QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No) != QMessageBox::Yes)
            return;
        DocumentStore::instance().removeDocument(id);
    });
    connect(m_exportBtn, &QPushButton::clicked, this, [this] {
        const int id = currentDocumentId();
        if (id <= 0)
            return;
        const KnowledgeDocument d = DocumentStore::instance().documentById(id);
        const QString dir = QFileInfo(d.sourcePath).absolutePath();
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("导出文档"),
            dir + QStringLiteral("/%1.md").arg(d.title),
            QStringLiteral("Markdown (*.md)"));
        if (path.isEmpty())
            return;
        // 关键画面类文档：缩略图随拷到 <目录>/thumbs/（Obsidian 导入即完整）
        if (!d.sourcePath.isEmpty())
            DocExport::exportKeyframeAssets(d.sourcePath, QFileInfo(path).absolutePath());
        if (DocExport::writeFile(path, d.bodyMd))
            Logger::instance().info(QStringLiteral("知识文档已导出：%1").arg(path));
        else
            QMessageBox::warning(this, QStringLiteral("导出失败"),
                                 QStringLiteral("写入文件失败，请检查目录权限。"));
    });

    // 文档视图锚点：跨层定位（双层体验的关键——见类注释）
    connect(m_view, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        if (url.scheme() == QLatin1String("zhiying")) {
            emit openJumpUrlRequested(url.toString());
            return;
        }
        if (url.scheme() == QLatin1String("ms")) { // 卡片面板同款时间链接
            emit seekRequested(url.path().mid(1).toLongLong() * 1000);
            return;
        }
        if (url.scheme() == QLatin1String("pdfpage")) {
            const QString path = url.path(); // QUrl 已解码，候选路径原样还原
            const QString doc = path.startsWith(QLatin1Char('/')) ? path.mid(1) : path;
            emit openPdfPageRequested(doc,
                                      QUrlQuery(url).queryItemValue(QStringLiteral("n")).toInt());
            return;
        }
        const QString frag = url.fragment();
        if (frag.startsWith(QStringLiteral("t="))) // 裸时间戳锚点（MdRender 旧稿兼容）
            emit seekRequested(qint64(frag.mid(2).toDouble() * 1000));
    });

    // 数据源驱动刷新（多实例并存：独立窗口与助手右侧各自监听同一信号）
    connect(&DocumentStore::instance(), &DocumentStore::changed, this, [this] { rebuild(); });
    rebuild();
}

QString KnowledgeLibraryWidget::documentHtml(const KnowledgeDocument &doc) const
{
    // 关键画面的 thumbs/ 相对引用：视频源按缩略图目录解析；其它类型无图
    const QString baseDir = (doc.type == QLatin1String("keyframes")
                             || doc.type == QLatin1String("card"))
                                ? FrameGrabber::thumbDirFor(doc.sourcePath)
                                : QString();
    return MdRender::toHtml(doc.bodyMd, baseDir);
}

int KnowledgeLibraryWidget::currentDocumentId() const
{
    const int row = m_list->currentRow();
    return (row >= 0 && row < m_docs.size()) ? m_docs.at(row).id : 0;
}

void KnowledgeLibraryWidget::rebuild()
{
    const QString typeFilter = m_typeFilter->currentData().toString();
    const QString needle = m_search->text().trimmed();
    m_docs.clear();
    for (const KnowledgeDocument &d : DocumentStore::instance().allDocuments()) {
        if (!typeFilter.isEmpty() && d.type != typeFilter)
            continue;
        if (!needle.isEmpty() && !d.title.contains(needle, Qt::CaseInsensitive))
            continue;
        m_docs.append(d);
    }
    m_list->clear();
    for (const KnowledgeDocument &d : m_docs) {
        auto *item = new QListWidgetItem(
            QStringLiteral("%1\n  %2 · v%3 · %4")
                .arg(d.title, typeLabel(d.type), QString::number(d.version),
                     d.updated.toString(QStringLiteral("MM-dd HH:mm"))));
        item->setToolTip(d.sourcePath.isEmpty() ? QStringLiteral("无挂靠来源") : d.sourcePath);
        m_list->addItem(item);
    }
    m_currentId = 0;
    m_view->clear();
    m_title->setText(QStringLiteral("选择左侧文档查看"));
    m_meta->clear();
    m_regenBtn->setEnabled(false);
    m_exportBtn->setEnabled(false);
    m_removeBtn->setEnabled(false);
}

void KnowledgeLibraryWidget::showDocument(int id)
{
    const KnowledgeDocument d = DocumentStore::instance().documentById(id);
    if (d.id <= 0)
        return;
    m_currentId = id;
    m_title->setText(d.title);
    m_meta->setText(QStringLiteral("%1 · 版本 v%2 · 更新于 %3 · 来源：%4")
                        .arg(typeLabel(d.type), QString::number(d.version),
                             d.updated.toString(QStringLiteral("yyyy-MM-dd HH:mm")),
                             d.sourcePath.isEmpty() ? QStringLiteral("无")
                                                    : QFileInfo(d.sourcePath).fileName()));
    m_view->setHtml(documentHtml(d));
    const bool canRegen = !d.sourcePath.isEmpty();
    m_regenBtn->setEnabled(canRegen);
    m_exportBtn->setEnabled(!d.bodyMd.isEmpty());
    m_removeBtn->setEnabled(true);
}
