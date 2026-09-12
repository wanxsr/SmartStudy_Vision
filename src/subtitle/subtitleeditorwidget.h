// ===== 字幕编辑器：以表格编辑当前视频字幕(文本/时间/增删/字幕开合)，可点击跳转播放位置。
#ifndef SUBTITLEEDITORWIDGET_H
#define SUBTITLEEDITORWIDGET_H

#include "subtitletypes.h"

#include <QColor>
#include <QWidget>
#include <QVector>

class QCheckBox;
class QLabel;
class QPushButton;
class QTableWidget;

// 底部“字幕编辑”视图：表格化编辑字幕 + 关键词高亮开关 + SRT 导入/导出。
// 高亮颜色由「设置→字体」的关键词颜色统一控制。
class SubtitleEditorWidget : public QWidget
{
    Q_OBJECT
public:
    explicit SubtitleEditorWidget(QWidget *parent = nullptr);

    void setVideo(const QString &path);
    QString videoPath() const { return m_path; }
    void reload();
    // 从字幕库刷新表格；正在编辑单元格时跳过（实时识别高频写库，避免打断输入）
    void refreshFromStore();
    bool hasContent() const;
    QVector<Subtitle::Cue> currentCues() const;

signals:
    void contentChanged();
    void seekRequested(qint64 ms);
    void highlightChanged(const QColor &color, bool enabled); // 颜色参数占位，颜色以设置为主

private:
    void buildUi();
    void refreshTable();
    void onCellChanged(int row, int column);
    void importSrt();
    void exportSrt();

    QPushButton *m_importBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QCheckBox *m_highlightCheck = nullptr;
    QLabel *m_hintLabel = nullptr;
    QTableWidget *m_table = nullptr;
    QString m_path;
    bool m_loading = false;
};

#endif // SUBTITLEEDITORWIDGET_H
