// ===== 子项目「知映字幕」主窗口：拖入视频（可多选）→ 管线处理 → 烧录预览 + 输出路径 =====
//        窗口只做展示与入口（拖拽/选择/argv），全部编排逻辑在 SubtitlePipeline（信号驱动）。
//        主区域 = 烧录效果预览（文件完成后自动/点行查看）；文件列表压缩在上部提示区下方。
#ifndef DROPWINDOW_H
#define DROPWINDOW_H

#include "previewpanel.h"
#include "subtitlepipeline.h"

#include <QColor>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>

class DropWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit DropWindow(QWidget *parent = nullptr);

    // 拖拽 / 文件对话框 / 命令行 argv 三个入口共用的入队口
    void enqueueFiles(const QStringList &paths);
    // 程序退出前调用：停队列 + 取消当前 + 停预览（子进程补杀由 main 在退出时统一做）
    void shutdown()
    {
        m_pipeline->stopAll();
        m_preview->clear();
    }

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    int rowFor(const QString &path) const; // 按路径找队列行号；无则 -1
    void setRowState(int row, const QString &state, const QColor &color);
    void chooseFiles();
    void clearPendingRows();
    void openOutputFolder();
    void updateButtons();
    // 让预览面板展示该视频的烧录效果（srt 不存在时不动作）
    void requestPreview(const QString &videoPath);
    void requestPreview(const QString &videoPath, const QString &srtPath);
    // 换字体/字号后重生成当前预览目标
    void requestPreviewIfAny();

    SubtitlePipeline *m_pipeline;
    QListWidget *m_list;        // 文件队列（文本 = 路径 + 状态；UserRole = 路径，UserRole+1 = 状态）
    PreviewPanel *m_preview;    // 烧录效果预览（主区域，吃掉剩余高度）
    QProgressBar *m_bar;
    QLabel *m_hint;             // 拖放提示区（列表上方，缩小版）
    QLabel *m_stageLabel;       // 当前阶段
    QLabel *m_resultLabel;      // 最近一次结果（含输出路径）
    QComboBox *m_sourceCombo;   // 识别语言（写自身命名空间 asr/language，独立于知映）
    QComboBox *m_targetCombo;   // 译文语言（subtool/targetLang，off=单语）
    QComboBox *m_modeCombo;     // 输出模式：烧录字幕视频（默认）/ 仅导出 srt（subtool/outputMode）
    QComboBox *m_fontCombo;     // 烧录字体：FontLibrary 免费可商用白名单（subtool/burnFont）
    QSpinBox *m_sizeSpin;       // 烧录字号 px 6~72（subtool/burnFontSize，默认 22）
    QPushButton *m_chooseBtn;
    QPushButton *m_cancelBtn;
    QPushButton *m_clearBtn;
    QPushButton *m_folderBtn;
    QString m_lastSrtPath;
    QString m_previewVideo;     // 预览面板当前展示的视频（换字体时重生成预览用）
    QString m_previewSrt;       // 对应的成稿 srt
};

#endif // DROPWINDOW_H
