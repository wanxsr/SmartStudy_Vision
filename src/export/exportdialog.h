// ===== 导出视频对话框（M7）：把当前视频按需处理导出为独立文件。
//        选项：输出路径 / 范围(整段或自定义) / 画质增强 / 降噪 / 跳过静音段(裁剪) / 烧录字幕。
//        处理通过本机 ffmpeg 完成，支持“跳过静音段”需要先有该视频的静音分析结果。
#ifndef EXPORTDIALOG_H
#define EXPORTDIALOG_H

#include <QByteArray>
#include <QDialog>
#include <QList>
#include <QStringList>

#include <functional>

#include "remaster.h" // Remaster::Request/Pipeline（真链增强/AI超分/插帧导出走管线）

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProcess;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QTimeEdit;

class ExportDialog : public QDialog
{
    Q_OBJECT
public:
    // durationMs 为 0 表示未知（用于整段导出时的进度估算）
    ExportDialog(const QString &srcPath, qint64 durationMs, QWidget *parent = nullptr);
    // 画质增强滤镜串来源（主窗口注入：返回播放器 Agent/手动参数的等价 FFmpeg 链，
    // 空 = 无可用参数，退回内置默认增强）。仍用于管线失败时的兼容回退。
    void setEnhanceChainProvider(std::function<QString()> provider)
    {
        m_enhanceChainProvider = std::move(provider);
    }
    // 画质增强真链参数来源（主窗口注入：播放器当前生效的四段参数）。
    // 勾「画质增强」的导出走 Remaster 管线（OpenCV 全分辨率逐帧，所见即所得）。
    void setEnhanceParamsProvider(std::function<VideoFx::Options()> provider)
    {
        m_enhanceParamsProvider = std::move(provider);
    }

private:
    struct Plan
    {
        QStringList args;   // ffmpeg 参数（不含可执行文件本身）
        QString label;      // 界面提示
        qint64 weightMs = 0; // 该步输出媒体时长，未知为 0
        bool pipeline = false; // true=本步走 Remaster 管线（args 不用）
    };

protected:
    // 导出进行中不允许关窗/Esc：会杀 ffmpeg 并残留临时目录与半截输出（2026-10-13 实审）
    void closeEvent(QCloseEvent *event) override;
    void reject() override;

private:
    bool ensureFfmpeg(QString *outPath) const;
    bool ensureTmpDir();
    void cleanupTmp();
    void buildPlans();
    void startNext();
    void startPipelineStep(); // 管线步骤（真链增强/AI超分/插帧）：进度/成败并入步骤状态机
    void onFinished(int code);
    // 半截输出清理的守卫：m_outTouched 且目标文件确实在本次运行中被写过（新建或
    // mtime 晚于起跑时刻）才删——ffmpeg 打开输入即死（损坏/不可读源）时根本没碰
    // 输出，目标路径上的旧成片必须原样保留（2026-10-15 探针实测抓到的残留误删）
    void removeTouchedOutput();
    void applyOptionsGuard();
    void updateEstimate(); // 勾选去静音/范围变化时刷新“预计裁剪”统计
    QString makeSubtitleFile(qint64 startShiftMs) const; // startShiftMs>0 时把字幕时间轴平移到截取片段内
    void finishSuccess();

    QString m_src;
    QString m_out;
    qint64 m_srcDurationMs = 0;
    bool m_hasCues = false;
    bool m_hasRanges = false;
    int m_probedHeight = 0; // 后台预探测的画面高度（烧录字幕字号换算用；<=0 回退 720）

    QLineEdit *m_outEdit = nullptr;
    QRadioButton *m_allRadio = nullptr;
    QRadioButton *m_rangeRadio = nullptr;
    QTimeEdit *m_startEdit = nullptr;
    QTimeEdit *m_endEdit = nullptr;
    QCheckBox *m_enhance = nullptr;
    QCheckBox *m_denoise = nullptr;
    QCheckBox *m_skipSilence = nullptr;
    QCheckBox *m_burnSub = nullptr;
    QCheckBox *m_srCheck = nullptr;    // AI 超分（工具存在才启用）
    QCheckBox *m_interpCheck = nullptr; // AI 插帧（工具存在才启用）
    QLabel *m_hint = nullptr;
    QLabel *m_estimate = nullptr; // 预计裁剪统计（勾选去静音且范围变化时刷新）
    QPlainTextEdit *m_log = nullptr;
    QProgressBar *m_progress = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_run = nullptr;
    QPushButton *m_cancel = nullptr;

    QList<Plan> m_plans;
    int m_step = 0;
    Plan m_fallbackPlan;        // 主路径失败后的兼容模式（强制重编码，含精确截段）
    bool m_hasFallback = false;
    bool m_fallbackUsed = false;
    Remaster::Pipeline *m_pipe = nullptr; // 管线步骤在跑实例（取消/守卫用）
    Remaster::Request m_pipeReq;          // 管线步骤请求（buildPlans 组装）
    std::function<VideoFx::Options()> m_enhanceParamsProvider; // 播放器参数 → 真链参数
    qint64 m_doneMs = 0;
    qint64 m_totalMs = 0;
    QString m_tmpDir;
    QString m_mergeTmp;
    QProcess *m_proc = nullptr;
    QByteArray m_errBuf;
    bool m_cancelled = false;
    bool m_finished = false;
    bool m_outTouched = false; // 最终步（写出 m_out）已开跑：取消/失败才允许删半截输出
    bool m_outExistedAtStart = false; // 起跑前目标文件是否已存在（removeTouchedOutput 判据）
    qint64 m_outSizeAtStart = -1;     // 起跑前目标文件尺寸（≠现尺寸=本次确实写过）
    bool m_outWriteSeen = false;      // 本步已见 out_time_us 进度=输出必已被 ffmpeg 截断重写
    std::function<QString()> m_enhanceChainProvider; // 播放器参数 → 等价滤镜串（导出联动）
};

#endif // EXPORTDIALOG_H
