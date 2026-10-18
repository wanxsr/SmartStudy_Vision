#include "knowledgehubwidget.h"

#include "knowledgedocwidget.h"
#include "videosummarywidget.h"

#include <QTabWidget>
#include <QVBoxLayout>

KnowledgeHubWidget::KnowledgeHubWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    // ---- 子视图页签（总览自带生成/保存；知识文档页自带生成/导图/导出工具行）----
    m_tabs = new QTabWidget(this);
    m_tabs->setDocumentMode(true);

    m_summary = new VideoSummaryWidget(m_tabs);
    m_tabs->addTab(m_summary, QStringLiteral("总览"));
    m_tabs->setTabToolTip(m_tabs->indexOf(m_summary), QStringLiteral("内容总结（详细笔记）"));
    // 总览的"当前视频/已识别字幕"两行文字放到页签行右侧（角落部件）：页签行不再只放页签，
    // 总览页顶部两行文字让位给正文（文本更新仍由 VideoSummaryWidget 内部逻辑驱动）
    if (auto *header = m_summary->headerWidget())
        m_tabs->setCornerWidget(header, Qt::TopRightCorner);

    m_doc = new KnowledgeDocWidget(m_tabs);
    m_tabs->addTab(m_doc, QStringLiteral("知识文档"));
    m_tabs->setTabToolTip(m_tabs->indexOf(m_doc),
                          QStringLiteral("知识文档（内容总结/知识卡片/知识点索引/知识地图 统一组稿）"));

    lay->addWidget(m_tabs, 1);
}

void KnowledgeHubWidget::setVideo(const QString &path, qint64 durationMs)
{
    m_summary->setVideo(path, durationMs);
    m_doc->setVideo(path);
}

void KnowledgeHubWidget::showSubView(int index)
{
    if (m_tabs && index >= 0 && index < m_tabs->count())
        m_tabs->setCurrentIndex(index);
}
