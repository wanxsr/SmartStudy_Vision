#include "cardspanel.h"

#include "cardeditdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>

namespace {

// 时间戳（列表/详情展示用，MM:SS / HH:MM:SS）
QString hmsLabel(qint64 ms)
{
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

QString escapeHtml(const QString &s)
{
    return QString(s).toHtmlEscaped();
}

// 摘要正文里的 [HH:MM:SS] / [MM:SS] 转成可点链接（ms://t/<秒>），与内容总结面板同款交互。
// 注意：秒值不能放在 host（"ms://765" 会被 QUrl 当 IPv4 字面量归一成 "0.0.2.253"，
// host().toLongLong() 恒为 0 → 点击时间戳永远跳到片头）；放在 path 不受归一化影响。
QString linkifyTimestamps(const QString &text)
{
    static const QRegularExpression re(
        QStringLiteral("\\[(\\d{1,2}:(\\d{1,2})(:\\d{1,2})?)\\]"));
    QString out;
    int pos = 0;
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        out += escapeHtml(text.mid(pos, m.capturedStart() - pos));
        const QStringList parts = m.captured(1).split(QLatin1Char(':'));
        qint64 sec = 0;
        for (const QString &p : parts)
            sec = sec * 60 + p.toLongLong();
        out += QStringLiteral("<a href=\"ms://t/%1\">[%2]</a>").arg(sec).arg(m.captured(1));
        pos = m.capturedEnd();
    }
    out += escapeHtml(text.mid(pos));
    return out;
}

} // namespace

CardsPanel::CardsPanel(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
    // 卡片增删改（生成完成/移除课程/删除单卡）→ 自动刷新当前视图
    connect(&CardStore::instance(), &CardStore::changed, this,
            [this](const QString &path) {
                if (path == m_path)
                    rebuild();
            });
}

void CardsPanel::buildUi()
{
    // 顶行：标题 + 操作按钮
    m_title = new QLabel(QStringLiteral("未打开视频"), this);
    m_title->setWordWrap(true);

    m_genBtn = new QPushButton(QStringLiteral("生成卡片"), this);
    m_genBtn->setToolTip(QStringLiteral("分段融合字幕与断点，云端逐段生成知识卡片（任务队列可见）"));
    // 手动新增：不经 AI，直接补一条自己的知识卡（与生成卡同库同权，可再编辑/导出）
    m_addBtn = new QPushButton(QStringLiteral("新增卡片"), this);
    m_addBtn->setToolTip(QStringLiteral("手动添加一张知识卡片（标题/摘要/详解/关键词/时间）"));
    // 导出按钮 = 下拉菜单：整合文档（单文件 Markdown，含总结+卡片+知识地图）为首选，
    // Markdown 笔记库增量同步为第二入口（两种导出互补，见 docexporter.h / obsidianexporter.h）
    m_exportBtn = new QPushButton(QStringLiteral("导出"), this);
    m_exportBtn->setToolTip(
        QStringLiteral("导出整合文档（内容总结+知识卡片+知识地图，单个 Markdown 文件）；"
                       "或增量同步到 Markdown 笔记库（兼容 Obsidian 等笔记软件）"));
    auto *exportMenu = new QMenu(m_exportBtn);
    exportMenu->addAction(QStringLiteral("整合文档（Markdown 单文件）"), this, [this]() {
        if (!m_path.isEmpty())
            emit exportDocRequested(m_path);
    });
    exportMenu->addAction(QStringLiteral("Markdown 笔记库（多文件，兼容 Obsidian）"), this, [this]() {
        if (!m_path.isEmpty())
            emit exportRequested(m_path);
    });
    m_exportBtn->setMenu(exportMenu);
    m_cfgBtn = new QPushButton(QStringLiteral("设置"), this);
    m_cfgBtn->setToolTip(QStringLiteral("笔记库目录与自动导出设置"));
    // 未打开视频前不可用（setVideo 里恢复）
    m_genBtn->setEnabled(false);
    m_addBtn->setEnabled(false);
    m_exportBtn->setEnabled(false);

    auto *btnRow = new QHBoxLayout;
    btnRow->addWidget(m_genBtn);
    btnRow->addWidget(m_addBtn);
    btnRow->addWidget(m_exportBtn);
    btnRow->addWidget(m_cfgBtn);


    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(QStringLiteral("color: #9aa4ad;"));

    // 过滤行：类型下拉 + 关键词
    m_typeFilter = new QComboBox(this);
    m_typeFilter->addItem(QStringLiteral("全部类型"));
    m_typeFilter->addItem(QStringLiteral("总结"));
    m_typeFilter->addItem(QStringLiteral("重点"));
    m_typeFilter->addItem(QStringLiteral("概念"));
    m_typeFilter->addItem(QStringLiteral("公式"));
    m_typeFilter->addItem(QStringLiteral("例题"));
    m_typeFilter->addItem(QStringLiteral("答疑"));
    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(QStringLiteral("按关键词/标题过滤"));
    m_filterEdit->setClearButtonEnabled(true);
    auto *filterRow = new QHBoxLayout;
    filterRow->addWidget(m_typeFilter);
    filterRow->addWidget(m_filterEdit, 1);

    // 答疑行：就地提问（云端流式作答，答案落成答疑卡）
    m_askEdit = new QLineEdit(this);
    m_askEdit->setPlaceholderText(QStringLiteral("向本课提问（云端答疑，答案带时间引用）"));
    m_askBtn = new QPushButton(QStringLiteral("提问"), this);
    m_askBtn->setEnabled(false);
    m_askStatus = new QLabel(this);
    m_askStatus->setStyleSheet(QStringLiteral("color: #9aa4ad;"));
    auto *askRow = new QHBoxLayout;
    askRow->addWidget(m_askEdit, 1);
    askRow->addWidget(m_askBtn);
    connect(m_askEdit, &QLineEdit::textChanged, this, [this](const QString &t) {
        m_askBtn->setEnabled(!t.trimmed().isEmpty() && !m_path.isEmpty()
                             && !m_askBtn->property("busy").toBool());
    });
    connect(m_askBtn, &QPushButton::clicked, this, [this]() {
        const QString q = m_askEdit->text().trimmed();
        if (!q.isEmpty() && !m_path.isEmpty())
            emit askRequested(m_path, q);
    });
    connect(m_askEdit, &QLineEdit::returnPressed, this, [this]() { m_askBtn->click(); });

    // 列表 + 详情（上下分割）
    m_list = new QListWidget(this);
    m_list->setWordWrap(true);
    m_list->setUniformItemSizes(false);
    // 右键编辑/删除卡片（误卡/过期答疑卡可清掉；CardStore::changed 会自动刷新列表）
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_list, &QListWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
                QListWidgetItem *it = m_list->itemAt(pos);
                if (!it)
                    return;
                if (!it->isSelected())
                    it->setSelected(true); // 点中未选的行先选中它，所见即所改/所删
                const int id = it->data(Qt::UserRole).toInt();
                QMenu menu(this);
                QAction *edit = menu.addAction(QStringLiteral("编辑该卡片"));
                QAction *del = menu.addAction(QStringLiteral("删除该卡片"));
                QAction *chosen = menu.exec(m_list->viewport()->mapToGlobal(pos));
                if (chosen == del) {
                    CardStore::instance().removeCard(id);
                } else if (chosen == edit) {
                    KnowledgeCard c = CardStore::instance().cardById(id);
                    if (c.id <= 0)
                        return;
                    if (editKnowledgeCard(this, c, false))
                        CardStore::instance().updateCard(c);
                }
            });
    m_detail = new QTextBrowser(this);
    m_detail->setOpenExternalLinks(false);
    m_split = new QSplitter(Qt::Vertical, this);
    m_split->addWidget(m_list);
    m_split->addWidget(m_detail);
    m_split->setStretchFactor(0, 5);
    m_split->setStretchFactor(1, 4);
    m_split->setChildrenCollapsible(false);

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(8, 6, 8, 6);
    lay->addWidget(m_title);
    lay->addLayout(btnRow);
    lay->addWidget(m_status);
    lay->addLayout(filterRow);
    lay->addLayout(askRow);
    lay->addWidget(m_askStatus);
    lay->addWidget(m_split, 1);

    connect(m_genBtn, &QPushButton::clicked, this, [this]() {
        if (!m_path.isEmpty())
            emit generateRequested(m_path);
    });
    connect(m_addBtn, &QPushButton::clicked, this, [this]() {
        if (m_path.isEmpty())
            return;
        KnowledgeCard c;
        c.path = m_path;
        c.type = KnowledgeCard::Segment;
        c.subType = QStringLiteral("concept"); // 手动卡默认"概念"类，表单里可改
        if (editKnowledgeCard(this, c, true))
            CardStore::instance().addCard(&c);
    });
    // 导出按钮带菜单：点击即弹菜单（setMenu 的按钮不再发 clicked，两个动作在菜单里发信号）
    connect(m_cfgBtn, &QPushButton::clicked, this, [this]() { emit settingsRequested(); });

    connect(m_typeFilter, &QComboBox::currentIndexChanged, this, [this](int) { rebuild(); });
    connect(m_filterEdit, &QLineEdit::textChanged, this, [this](const QString &) { rebuild(); });

    // 单击列表项：只展示详情（不跳转，避免浏览卡片时视频乱跳）
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        const int id = item->data(Qt::UserRole).toInt();
        for (const KnowledgeCard &c : m_cards) {
            if (c.id == id) {
                showCard(c);
                break;
            }
        }
    });
    // 双击列表项：展示并跳转到卡片起始位置
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        const int id = item->data(Qt::UserRole).toInt();
        for (const KnowledgeCard &c : m_cards) {
            if (c.id == id) {
                showCard(c);
                if (c.startMs > 0)
                    emit seekRequested(c.startMs);
                break;
            }
        }
    });
    // 详情里的时间戳链接 → 跳转（href = ms://t/<秒>，path 不受 QUrl 主机名归一化影响）
    connect(m_detail, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        if (url.scheme() == QLatin1String("ms"))
            emit seekRequested(url.path().mid(1).toLongLong() * 1000);
    });
}

void CardsPanel::setVideo(const QString &path, qint64 durationMs)
{
    if (m_path == path) {
        if (durationMs > 0)
            m_durationMs = durationMs;
        return;
    }
    m_path = path;
    m_durationMs = durationMs;
    m_title->setText(path.isEmpty()
                         ? QStringLiteral("未打开视频")
                         : QFileInfo(path).fileName());
    m_exportBtn->setEnabled(!path.isEmpty());
    m_addBtn->setEnabled(!path.isEmpty());
    m_detail->clear();
    setGenerating(false, QString());
    setAskBusy(false, QString());
    rebuild();
}

void CardsPanel::setAskBusy(bool busy, const QString &info)
{
    m_askBtn->setProperty("busy", busy); // 供 textChanged 判定（回答中不许再发问）
    m_askBtn->setEnabled(!busy && m_askEdit && !m_askEdit->text().trimmed().isEmpty());
    m_askEdit->setEnabled(!busy);
    m_askStatus->setText(busy ? (info.isEmpty() ? QStringLiteral("作答中…") : info) : QString());
}

void CardsPanel::presentAnswer(const QString &question, const QString &answer)
{
    QString html = QStringLiteral("<h3>问：%1</h3>").arg(escapeHtml(question));
    html += QStringLiteral("<p>%1</p>").arg(linkifyTimestamps(answer));
    html += QStringLiteral("<p style=\"color:#9aa4ad;\">已存为答疑卡（下方列表可选「答疑」类型查看）</p>");
    m_detail->setHtml(html);
}

void CardsPanel::setGenerating(bool busy, const QString &info)
{
    m_genBtn->setEnabled(!busy && !m_path.isEmpty());
    m_status->setText(busy ? (info.isEmpty() ? QStringLiteral("排队中…") : info) : QString());
}

void CardsPanel::rebuild()
{
    m_cards = m_path.isEmpty() ? QVector<KnowledgeCard>()
                               : CardStore::instance().cardsFor(m_path);

    // 过滤条件：类型（下拉）+ 关键词（标题/摘要/关键词匹配）
    const int typeSel = m_typeFilter ? m_typeFilter->currentIndex() : 0;
    const QString needle = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
    QVector<KnowledgeCard> shown;
    for (const KnowledgeCard &c : m_cards) {
        if (typeSel > 0) {
            const bool isQa = typeSel == 6;
            static const char *kSubTypes[5] = { "summary", "keypoint", "concept", "formula",
                                                "example" };
            if (isQa) {
                if (c.type != KnowledgeCard::Qa)
                    continue;
            } else if (c.type != KnowledgeCard::Segment
                       || c.subType != QLatin1String(kSubTypes[typeSel - 1])) {
                continue;
            }
        }
        if (!needle.isEmpty() && !c.title.contains(needle, Qt::CaseInsensitive)
            && !c.summary.contains(needle, Qt::CaseInsensitive)
            && !c.detail.contains(needle, Qt::CaseInsensitive)) {
            bool kwHit = false;
            for (const QString &k : c.keywords) {
                if (k.contains(needle, Qt::CaseInsensitive)) {
                    kwHit = true;
                    break;
                }
            }
            if (!kwHit)
                continue;
        }
        shown << c;
    }

    // 列表刷新（尽量保住选中项）。显示顺序：【类型】→ 名称 → 时间（用户定）
    const int prevId =
        m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toInt() : -1;
    m_list->clear();
    for (const KnowledgeCard &c : shown) {
        auto *item = new QListWidgetItem(m_list);
        const QString typeName = c.type == KnowledgeCard::Qa
                                     ? QStringLiteral("答疑")
                                     : KnowledgeCard::subTypeName(c.subType);
        item->setText(QStringLiteral("【%1】%2 · %3")
                          .arg(typeName,
                               c.title.isEmpty() ? QStringLiteral("(无标题)") : c.title,
                               hmsLabel(c.startMs)));
        item->setToolTip(c.summary);
        item->setData(Qt::UserRole, c.id);
        if (c.id == prevId)
            item->setSelected(true);
    }
    if (m_cards.isEmpty()) {
        // 生成中不覆盖 setGenerating 写入的进度文案
        if (m_genBtn->isEnabled())
            m_status->setText(m_path.isEmpty()
                                  ? QString()
                                  : QStringLiteral("暂无卡片：点「生成卡片」从字幕与断点提炼"));
    } else if (m_genBtn->isEnabled()) {
        m_status->setText(QString());
    }
}

void CardsPanel::showCard(const KnowledgeCard &card)
{
    m_detail->setHtml(toDetailHtml(card));
}

QString CardsPanel::toDetailHtml(const KnowledgeCard &card)
{
    QString html = QStringLiteral("<h3>%1</h3>").arg(escapeHtml(card.title));
    html += QStringLiteral("<p style=\"color:#9aa4ad;\">[%1] · %2")
                .arg(hmsLabel(card.startMs),
                     card.type == KnowledgeCard::Qa
                         ? QStringLiteral("答疑")
                         : KnowledgeCard::subTypeName(card.subType));
    if (card.endMs > card.startMs)
        html += QStringLiteral(" · %1").arg(hmsLabel(card.endMs));
    if (!card.keywords.isEmpty())
        html += QStringLiteral(" · %1").arg(escapeHtml(card.keywords.join(QStringLiteral("、"))));
    html += QStringLiteral("</p>");
    // 断点帧缩略图（二期结合断点画面）：直接内嵌显示；
    // 本地路径经 QUrl 编码（Windows 用户名含中文/空格时裸路径会加载失败）
    if (!card.thumbPath.isEmpty() && QFile::exists(card.thumbPath))
        html += QStringLiteral("<p><img src=\"%1\" width=\"240\"></p>")
                    .arg(QString::fromUtf8(QUrl::fromLocalFile(card.thumbPath).toEncoded()));
    if (!card.summary.isEmpty())
        html += QStringLiteral("<p>%1</p>").arg(linkifyTimestamps(card.summary));
    // 详细讲解（分段卡深化产物）：按卡片类型的展开说明，正文保留换行分点
    if (!card.detail.isEmpty())
        html += QStringLiteral(
                    "<p style=\"color:#c8cdd2;\"><b>详解</b></p>"
                    "<div style=\"white-space:pre-wrap;\">%1</div>")
                    .arg(linkifyTimestamps(card.detail));
    return html;
}
