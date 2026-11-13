// ===== 字幕编辑器：以表格编辑当前视频字幕(文本/时间/增删/字幕开合)，可点击跳转播放位置。
#ifndef SUBTITLEEDITORWIDGET_H
#define SUBTITLEEDITORWIDGET_H

#include "subtitletypes.h"

#include <QColor>
#include <QWidget>
#include <QVector>

class QLabel;
class QPushButton;
class QTableWidget;
class QTimer;

// 字幕面板（工具栏「字幕面板」开关控制显隐）：表格化编辑字幕 + 关键词高亮开关 + SRT 导入/导出。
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
    void polishRequested();    // 手动 AI 校对当前视频字幕（不再自动执行）
    void translateRequested(); // 翻译当前视频字幕（入队 TaskOp::Translate，双语）

private:
    void buildUi();
    void refreshTable();
    void onCellChanged(int row, int column);
    void importSrt();
    void exportSrt();
    void insertRowAfter(int row);       // 所选行后插入空白字幕行
    void deleteSelectedRows();          // 删除所选字幕行
    void flashHint(const QString &msg); // 提示行短暂变红显示错误信息

    QPushButton *m_polishBtn = nullptr;    // AI 校对（手动触发）
    QPushButton *m_translateBtn = nullptr; // 翻译字幕（手动触发，入队列）
    QPushButton *m_importBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QLabel *m_hintLabel = nullptr;
    QTableWidget *m_table = nullptr;
    QTimer *m_hintResetTimer = nullptr; // 错误提示恢复常驻文案（单次）
    QString m_path;
    bool m_loading = false;
};

#endif // SUBTITLEEDITORWIDGET_H
