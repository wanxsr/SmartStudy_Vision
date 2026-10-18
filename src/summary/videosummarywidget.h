// ===== 内容总结面板（纯展示视图）=====
//        总结 = Markdown 渲染视图（时间戳/链接可点），与知识文档同源渲染。
//        生成入口已收敛到左侧 AI 对话（说「生成内容总结」即可）——本面板不再放
//        生成/编辑按钮（2026-10-08 用户定案：控件全删，对话即交互）。
//        生成中/完成/失败状态由主窗口 setGenerating/presentResult/presentError 驱动。
#ifndef VIDEOSUMMARYWIDGET_H
#define VIDEOSUMMARYWIDGET_H

#include <QString>
#include <QWidget>

class QLabel;
class QTextBrowser;

class VideoSummaryWidget : public QWidget
{
    Q_OBJECT
public:
    explicit VideoSummaryWidget(QWidget *parent = nullptr);

    QString videoPath() const { return m_path; }
    // 头部信息条（"当前视频：…"/"已识别字幕 至 …"两行，右对齐）：不在本页布局内，
    // 由 KnowledgeHubWidget 取走放到页签行右侧（QTabWidget 角落），文本更新仍由本类驱动。
    QWidget *headerWidget() const { return m_header; }
    // 绑定视频（切换视频时调用）；durationMs<=0 表示未知。会清空上一份总结。
    void setVideo(const QString &path, qint64 durationMs);
    // 生成中/排队中：显示状态（由主窗口驱动）
    void setGenerating(bool busy, const QString &info);
    // 总结结果/失败回填（由主窗口在任务结束时调用）
    void presentResult(const QString &markdown);
    // 流式增量（已累积到当前的全文）：渲染视图贴底跟随，节流由调用方（TaskManager 400ms）保证
    void presentPartial(const QString &markdown);
    void presentError(const QString &reason);

signals:
    // 点击 [时间戳] → 跳到该时刻（渲染视图锚点）
    void seekRequested(qint64 startMs);

private:
    void buildUi();
    void renderCurrent(); // m_savedText/流式文本 → MdRender 渲染
    void updateCoverage(); // 已识别字幕覆盖时长 vs 总时长

    QWidget *m_header = nullptr; // 头部信息条容器（被知识面板设为页签角落部件）
    QLabel *m_title = nullptr;
    QLabel *m_coverage = nullptr;
    QTextBrowser *m_view = nullptr; // 内容区（Markdown 渲染；时间戳锚点可点）
    QLabel *m_status = nullptr;

    QString m_path;
    qint64 m_durationMs = 0;
    QString m_savedText;  // 库内成稿（= 当前渲染的内容基线）
    QString m_streamText; // 流式中的半成品（渲染用；成功/失败归宿见 presentResult/presentError）
};

#endif // VIDEOSUMMARYWIDGET_H
