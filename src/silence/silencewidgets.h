// ===== 静音分析面板：触发静音检测、表格展示静音段、自动跳过开关与跳转/清空。
#ifndef SILENCEWIDGETS_H
#define SILENCEWIDGETS_H

#include <QWidget>

class QCheckBox;
class QLabel;
class QPushButton;
class QTableWidget;

// 底部"静音分析"面板：分析当前视频的静音段，可选择自动跳过。
class SilencePanelWidget : public QWidget
{
    Q_OBJECT
public:
    explicit SilencePanelWidget(QWidget *parent = nullptr);

    void setVideoPath(const QString &path);
    QString videoPath() const { return m_path; }
    void reload();

    void setAnalyzing(bool on);
    bool autoSkip() const;
    void setAutoSkip(bool on);

signals:
    void analyzeRequested(const QString &path);
    void autoSkipToggled(bool on);
    void jumpRequested(qint64 startMs);
    void clearRequested();

private:
    QString m_path;
    QTableWidget *m_table = nullptr;
    QCheckBox *m_autoSkipChk = nullptr;
    QPushButton *m_btnAnalyze = nullptr;
    QLabel *m_info = nullptr;
    bool m_analyzing = false;
};

#endif // SILENCEWIDGETS_H
