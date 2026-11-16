// ===== 知识库（双层架构的知识层统一展示面）：文档列表（类型筛选+搜索）+ Markdown
//        渲染视图（MdRender 同源）+ 再生成/导出/删除。可多实例并存（独立知识库窗口 +
//        AI 助手右侧各一），全部由 DocumentStore::changed 信号驱动同步。
//        只做展示与请求：再生成经 regenerateRequested 信号交主窗口编排（对应任务队列）；
//        删除/导出就地完成（纯本地）。跨层锚点：视图内 [▶视频 MM:SS] / [p.N] / zhiying://
//        全部可点，点击换层定位——双层体验不割裂的关键。
#ifndef KNOWLEDGELIBRARYWIDGET_H
#define KNOWLEDGELIBRARYWIDGET_H

#include <QWidget>

class QComboBox;
class QLineEdit;
class QListWidget;
class QLabel;
class QPushButton;
class QTextBrowser;

class KnowledgeLibraryWidget : public QWidget
{
    Q_OBJECT
public:
    explicit KnowledgeLibraryWidget(QWidget *parent = nullptr);

signals:
    void seekRequested(qint64 ms);                    // 时间锚点 [MM:SS]/#t= → 视频层 seek
    void openJumpUrlRequested(const QString &url);    // zhiying:// 协议 → 主窗口协议跳转
    void openPdfPageRequested(const QString &pdfPath, int page); // [p.N] → 文献层定位
    void regenerateRequested(const QString &type, const QString &sourcePath); // 再生成 → 主窗口入队编排

private:
    void rebuild();                       // 按 筛选+搜索 从 DocumentStore 重读列表
    void showDocument(int id);            // 右侧渲染指定文档
    QString documentHtml(const class KnowledgeDocument &doc) const; // body_md → HTML（含图片 baseDir）
    int currentDocumentId() const;        // 列表选中项 → 文档 id

    QComboBox *m_typeFilter = nullptr;
    QLineEdit *m_search = nullptr;
    QListWidget *m_list = nullptr;
    QLabel *m_title = nullptr;
    QLabel *m_meta = nullptr;
    QTextBrowser *m_view = nullptr;
    QPushButton *m_regenBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QPushButton *m_removeBtn = nullptr;
    QVector<class KnowledgeDocument> m_docs; // 筛选后的行（列表 ↔ 文档映射）
    int m_currentId = 0;
};

#endif // KNOWLEDGELIBRARYWIDGET_H
