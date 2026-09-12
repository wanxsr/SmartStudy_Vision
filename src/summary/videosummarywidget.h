// ===== 内容总结面板 =====
//        只做展示层：把当前视频字幕交给本地 LLM 生成结构化笔记，结果由主窗口/任务队列
//        完成后再回填此处（绘制、复制/导出、时间戳跳转）。生成器移到 TaskManager，
//        这样“内容总结”也成为任务队列里可见的一条操作，且能等该视频字幕识别完整再执行。
#ifndef VIDEOSUMMARYWIDGET_H
#define VIDEOSUMMARYWIDGET_H

#include <QString>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPushButton;
class QTextBrowser;

class VideoSummaryWidget : public QWidget
{
    Q_OBJECT
public:
    explicit VideoSummaryWidget(QWidget *parent = nullptr);

    QString videoPath() const { return m_path; }
    // 绑定视频（切换视频时调用）；durationMs<=0 表示未知。会清空上一份总结。
    void setVideo(const QString &path, qint64 durationMs);
    // 生成中/排队中：禁用「生成总结」并显示状态（由主窗口驱动）
    void setGenerating(bool busy, const QString &info);
    // 总结结果/失败回填（由主窗口在任务结束时调用）
    void presentResult(const QString &markdown);
    void presentError(const QString &reason);

signals:
    void generateRequested(const QString &path, bool withFrames); // 点「生成总结」→ 主窗口入任务队列（withFrames=附断点画面）
    void seekRequested(qint64 ms);

private:
    void buildUi();
    void renderMarkdown(const QString &raw);
    void updateCoverage(); // 已识别字幕覆盖时长 vs 总时长
    static QString toSummaryHtml(const QString &raw);

    QLabel *m_title = nullptr;
    QLabel *m_coverage = nullptr;
    QTextBrowser *m_view = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_genBtn = nullptr;
    QCheckBox *m_framesChk = nullptr;   // 结合断点画面（用户自设断点处截图）
    QPushButton *m_copyBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QString m_path;
    qint64 m_durationMs = 0;
    QString m_plainCache; // 最近一次总结的纯文本（复制/导出用）
};

#endif // VIDEOSUMMARYWIDGET_H