// ===== 知识文档页：AI 助手窗口的统一知识展示层（取代 卡片/知识点/导图/术语网 专门模块）=====
//        渲染 DocExport::buildDocument 组稿的 Markdown（内嵌转 HTML）：内容总结 + 知识卡片
//        + 知识点索引 + 知识地图，[MM:SS]/[H:MM:SS] 时间戳可点跳转播放器。
//        数据变化自动重渲染（CardStore/KnowledgeStore/MindMapStore changed 内部接线；
//        总结成稿无信号，由主窗口在落库后显式 refresh()）。
//        「读」在本页，「写」走对话（maintain 指令）与高级编辑弹窗（知识点面板）。
#ifndef KNOWLEDGEDOCWIDGET_H
#define KNOWLEDGEDOCWIDGET_H

#include <QString>
#include <QWidget>

class QLabel;
class QTextBrowser;

class KnowledgeDocWidget : public QWidget
{
    Q_OBJECT
public:
    explicit KnowledgeDocWidget(QWidget *parent = nullptr);

    void setVideo(const QString &path); // 换绑视频（重渲染；空=清空）
    QString videoPath() const { return m_path; }
    void refresh();                     // 重新组稿渲染（材料变化/任务完成后调用）

signals:
    void seekRequested(qint64 ms);                     // 点时间戳 → 播放器跳转
    void linkActivated(const QString &url);            // 点 zhiying:// 等外链 → 主窗口 openJumpUrl
    void generateRequested(const QString &path);       // 生成/更新文档 → 主窗口编排缺项任务
    void mindMapRequested();                           // 「导图」→ 弹出知识地图大窗
    void advancedEditRequested();                      // 「高级编辑」→ 知识点管理弹窗
    void exportDocRequested(const QString &path);      // 导出整合文档 .md
    void exportObsidianRequested(const QString &path); // 导出 Obsidian Vault

private:
    void buildUi();

    QString m_path;
    bool m_hasContent = false;
    QTextBrowser *m_view = nullptr;
    QLabel *m_stats = nullptr;
    class QPushButton *m_generateBtn = nullptr;
    class QPushButton *m_mapBtn = nullptr;
    class QPushButton *m_editBtn = nullptr;
    class QPushButton *m_exportDocBtn = nullptr;
    class QPushButton *m_exportObsidianBtn = nullptr;
};

#endif // KNOWLEDGEDOCWIDGET_H
