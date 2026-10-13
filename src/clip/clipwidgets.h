// ===== 断点 UI：底部「断点」面板（断点表格 + 手动添加/关键词检测/AI 自动断点/增删/跳转）。
#ifndef CLIPWIDGETS_H
#define CLIPWIDGETS_H

#include <QWidget>

class QLineEdit;
class QPushButton;
class QTableWidget;

// 底部"断点"面板（原「断点管理」+右栏「断点标签」合并）：断点表格 + 手动添加 /
// 关键词检测 / AI 自动断点（表格行的右键菜单提供跳转/重命名/删除/清空）。
class ClipManagerWidget : public QWidget
{
    Q_OBJECT
public:
    explicit ClipManagerWidget(QWidget *parent = nullptr);

    void setVideoPath(const QString &path);
    QString videoPath() const { return m_path; }
    void reload();

signals:
    void keywordDetectRequested(const QString &keywordText);
    // 「AI 自动断点」：云端从字幕自动提取关键断点；guidance 为关键词框内容（关注点，空=自动切分）
    void aiClipRequested(const QString &guidance);
    void jumpRequested(qint64 startMs);

private slots:
    void onCellDoubleClicked(int row, int col);

private:
    void populate();
    void refreshEnabled();
    QTableWidget *makeTable();
    void renameClipAt(int row);

    QString m_path;
    QTableWidget *m_table = nullptr;
    QLineEdit *m_keywordEdit = nullptr;
    bool m_selfUpdate = false;
};

#endif // CLIPWIDGETS_H
