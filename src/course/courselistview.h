// ===== 课程列表：展示已导入的视频文件，右键提供播放/生成字幕/检测断点/静音分析等操作。
#ifndef COURSELISTVIEW_H
#define COURSELISTVIEW_H

#include <QWidget>

class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QIcon;

// 课程列表（右栏 Tab1）：搜索过滤 + 文件列表 + 状态图标 + 右键菜单。
class CourseListView : public QWidget
{
    Q_OBJECT
public:
    enum Status { Normal = 0, Processing, Done, Failed };

    explicit CourseListView(QWidget *parent = nullptr);

    void addPath(const QString &path, Status status = Normal);
    void addPaths(const QStringList &paths, Status status = Normal);
    bool hasPath(const QString &path) const;
    void setStatus(const QString &path, Status status);
    void removePath(const QString &path);
    void clearAll();
    QStringList paths() const;
    QStringList selectedPaths() const;
    QString pathAt(int row) const;
    int count() const;

    // 观看历史标记：播放过的条目加 ✓ 前缀、tooltip 追加续播/次数/上次时间。
    // resumeMs<0 或无记录时用 clearPlayedMark 还原。
    void applyPlayed(const QString &path, qint64 resumeMs, qint64 durationMs,
                     int playCount, qint64 updatedAt);
    void clearPlayedMark(const QString &path);

signals:
    void fileActivated(const QString &path);
    void actionRequested(const QString &path, const QString &action);

private:
    void buildUi();
    void onSearchChanged(const QString &text);
    void onItemDoubleClicked(QListWidgetItem *item);
    void showContextMenu(const QPoint &pos);
    QIcon statusIcon(Status status) const;

    QLineEdit *m_search = nullptr;
    QListWidget *m_list = nullptr;
};

#endif // COURSELISTVIEW_H
