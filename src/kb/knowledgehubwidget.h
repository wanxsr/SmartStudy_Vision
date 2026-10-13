// ===== 知识内容区（AI 助手窗口右侧）：原「总结 / 卡片 / 知识点 / 导图 / 术语网」五页签
//        收敛为两页签（2026-10-07 用户定案）：总览(内容总结详细笔记) | 知识文档
//        （卡片/知识点/导图统一组稿渲染；导图经文档页按钮弹窗；术语网已下线）。
//        各子视图的生成入口收敛到助手对话与文档页工具行；
//        本类只做容器与转发：子视图信号仍由主窗口经访问器直接接线。
#ifndef KNOWLEDGEHUBWIDGET_H
#define KNOWLEDGEHUBWIDGET_H

#include <QString>
#include <QWidget>

class KnowledgeDocWidget;
class QTabWidget;
class VideoSummaryWidget;

class KnowledgeHubWidget : public QWidget
{
    Q_OBJECT
public:
    explicit KnowledgeHubWidget(QWidget *parent = nullptr);

    // 子视图访问器（主窗口接线用）
    VideoSummaryWidget *summaryWidget() const { return m_summary; }
    KnowledgeDocWidget *docWidget() const { return m_doc; }

    // 切换视频：转发给总览与知识文档（导图弹窗由主窗口 setCurrentVideo 跟随播放）
    void setVideo(const QString &path, qint64 durationMs);

    // 切到指定子视图页（0 总览 / 1 知识文档；AI 助手代用户跳页用）
    void showSubView(int index);

private:
    QTabWidget *m_tabs = nullptr;
    VideoSummaryWidget *m_summary = nullptr;
    KnowledgeDocWidget *m_doc = nullptr;
};

#endif // KNOWLEDGEHUBWIDGET_H
