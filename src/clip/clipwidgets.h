// ===== 断点 UI：右侧「断点标签」列表面板 + 底部「断点管理」面板(场景开关/关键词检测/增删/跳转)。
#ifndef CLIPWIDGETS_H
#define CLIPWIDGETS_H

#include <QWidget>

class QCheckBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTableWidget;

// 右侧"断点标签"面板：当前视频断点的紧凑列表，双击跳转、右键删除。
class ClipListPanel : public QWidget
{
    Q_OBJECT
public:
    explicit ClipListPanel(QWidget *parent = nullptr);

    void setVideoPath(const QString &path);
    QString videoPath() const { return m_path; }
    void reload();

signals:
    void jumpRequested(qint64 startMs);
    void deleteRequested(int index);
    void clearRequested();

private:
    QString m_path;
    QListWidget *m_list = nullptr;
};

// 底部"断点管理"面板：手动添加 / 关键词检测 / 实时场景检测 / 表格管理
//（表格行的右键菜单提供跳转/删除/清空）。
class ClipManagerWidget : public QWidget
{
    Q_OBJECT
public:
    explicit ClipManagerWidget(QWidget *parent = nullptr);

    void setVideoPath(const QString &path);
    QString videoPath() const { return m_path; }
    void reload();

signals:
    void manualAddRequested();
    void keywordDetectRequested(const QString &keywordText);
    void aiLabelRequested(); // 「AI 打关键词」：用本地大模型给断点生成主题关键词标签
    void jumpRequested(qint64 startMs);

private slots:
    void onCellDoubleClicked(int row, int col);

private:
    void populate();
    void refreshEnabled();
    QTableWidget *makeTable();

    QString m_path;
    QTableWidget *m_table = nullptr;
    QLineEdit *m_keywordEdit = nullptr;
    QPushButton *m_btnAdd = nullptr;
    QPushButton *m_btnAiLabel = nullptr;
    bool m_selfUpdate = false;
};

#endif // CLIPWIDGETS_H
