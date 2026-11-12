#include "previewpanel.h"

#include "logger.h"
#include "mediautils.h"
#include "processregistry.h"
#include "subtitletypes.h"
#include "theme.h"
#include "videoburner.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLabel>
#include <QPixmap>
#include <QProcess>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace {

// 预览片段长度：用户定案「实时演示烧录效果，演示时长 8 秒」——抽帧数秒级完成，
// 出稿即可看，观感接近实时
constexpr qint64 kPreviewLenMs = 8 * 1000;
// 轮播帧率：5fps 对字幕演示足够（烧录字幕的画面主体是静态文字），40 帧 = 8 秒一圈
constexpr int kFramesPerSec = 5;
constexpr int kFrameMs = 1000 / kFramesPerSec;
// 预览起点提前量：第一句字幕前 0.8s，能看到字幕"出现"的瞬间
constexpr qint64 kFirstCueLeadMs = 800;

// ms → HH:MM:SS（用户偏好：时间显示只到秒）
QString fmtTime(qint64 ms)
{
    const qint64 s = qMax<qint64>(0, ms / 1000);
    return QStringLiteral("%1:%2:%3")
        .arg(s / 3600, 2, 10, QLatin1Char('0'))
        .arg(s / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(s % 60, 2, 10, QLatin1Char('0'));
}

constexpr auto kPlaceholderText =
    "处理完成后在此实时预览烧录字幕效果\n（从第一句字幕起 8 秒，与导出同字体同字号同样式）";

} // namespace

PreviewPanel::PreviewPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);

    // 占位页与画面页二选一（QStackedWidget 切换式，避免布局抖动）
    m_stack = new QStackedWidget(this);
    m_placeholder = new QLabel(QString::fromUtf8(kPlaceholderText), this);
    m_placeholder->setAlignment(Qt::AlignCenter);
    m_placeholder->setWordWrap(true);
    m_placeholder->setStyleSheet(
        QStringLiteral("color: #%1; background: transparent;")
            .arg(Theme::colorHint().name().mid(1)));
    m_stack->addWidget(m_placeholder);
    m_frame = new QLabel(this);
    m_frame->setAlignment(Qt::AlignCenter);
    m_frame->setStyleSheet(QStringLiteral("background: #141414;"));
    m_stack->addWidget(m_frame);
    m_stack->setStyleSheet(QStringLiteral(
        "QStackedWidget { border: 1px dashed #5A5A5A; border-radius: 6px; }"));
    lay->addWidget(m_stack, 1);

    m_caption = new QLabel(this);
    m_caption->setAlignment(Qt::AlignCenter);
    m_caption->setStyleSheet(
        QStringLiteral("color: #%1; background: transparent;")
            .arg(Theme::colorHint().name().mid(1)));
    lay->addWidget(m_caption);

    m_timer = new QTimer(this);
    m_timer->setInterval(kFrameMs);
    connect(m_timer, &QTimer::timeout, this, [this] {
        if (m_frames.isEmpty())
            return;
        m_frameIdx = (m_frameIdx + 1) % m_frames.size(); // 循环轮播
        const QPixmap pm(m_frames.at(m_frameIdx));
        if (!pm.isNull())
            m_frame->setPixmap(
                pm.scaled(m_frame->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    });
}

PreviewPanel::~PreviewPanel()
{
    // 停抽帧（kill 后 ProcessRegistry 在程序退出统一补杀；残件留给哈希重建自愈）
    if (m_proc) {
        m_proc->disconnect(this);
        if (m_proc->state() != QProcess::NotRunning)
            m_proc->kill();
        m_proc->deleteLater();
        m_proc = nullptr;
    }
}

void PreviewPanel::showFor(const QString &videoPath, const QString &srtPath,
                           const QString &fontFamily, int fontSize)
{
    if (videoPath.isEmpty() || srtPath.isEmpty() || !QFileInfo::exists(videoPath)
        || !QFileInfo::exists(srtPath)) {
        clear();
        return;
    }
    // 预览窗口对齐到第一句字幕（用户定案：展示"前 8 秒具备文本"的画面）：
    // 起点 = 第一句起点前 0.8s（能看到字幕"出现"的瞬间），无字幕则明确提示
    QFile srtFile(srtPath);
    if (!srtFile.open(QIODevice::ReadOnly)) {
        clear();
        return;
    }
    const QVector<Subtitle::Cue> cues = Subtitle::parseSrt(srtFile.readAll());
    if (cues.isEmpty()) {
        ++m_genSeq;
        m_videoPath = videoPath;
        m_srtPath = srtPath;
        m_timer->stop();
        m_frames.clear();
        m_stack->setCurrentWidget(m_placeholder);
        setPlaceholder(QStringLiteral("该视频暂无字幕文本（识别为空/纯音乐），无可预览内容"));
        m_caption->clear();
        return;
    }
    m_firstCueMs = cues.first().start;
    ++m_genSeq; // 作废在途探测/抽帧回调
    // 同视频同样式的帧序列本次会话已生成过（起点/时长说明仍有效）：直接轮播。
    // 注意须在改写成员前判断——换字体/字号/视频必然重新生成，保证说明行与画面一致
    const bool sameTarget = (videoPath == m_videoPath && fontFamily == m_font
                             && fontSize == m_fontSize && !m_frames.isEmpty());
    if (sameTarget) {
        playFrames();
        return;
    }
    m_videoPath = videoPath;
    m_srtPath = srtPath;
    m_font = fontFamily;
    m_fontSize = fontSize;
    m_framesDir =
        QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
            .absoluteFilePath(
                QStringLiteral("zhiying_sub_frames_%1")
                    .arg(QString::fromLatin1(
                        QCryptographicHash::hash((videoPath + QLatin1Char('|') + fontFamily
                                                  + QLatin1Char('|')
                                                  + QString::number(fontSize))
                                                     .toUtf8(),
                                                 QCryptographicHash::Md5)
                            .toHex()
                            .left(16))));

    if (m_proc) { // 换字体/字号/视频：取消在途抽帧（finished 回调经代次守卫作废）
        m_proc->disconnect(this);
        if (m_proc->state() != QProcess::NotRunning)
            m_proc->kill();
        m_proc->deleteLater();
        m_proc = nullptr;
    }
    m_frames.clear();
    m_frameIdx = -1;
    m_timer->stop();
    QDir(m_framesDir).removeRecursively(); // 上一目标的残帧

    // 后台探测时长/分辨率（GUI 线程不做同步 ffmpeg 等待，与主程序 ExportDialog 同做法）
    m_stack->setCurrentWidget(m_placeholder);
    setPlaceholder(QStringLiteral("正在准备预览…"));
    m_caption->setText(QFileInfo(videoPath).fileName() + QStringLiteral("　预览准备中…"));
    const int gen = m_genSeq;
    auto *watcher = new QFutureWatcher<VideoBurn::MediaInfo>(this);
    connect(watcher, &QFutureWatcher<VideoBurn::MediaInfo>::finished, this,
            [this, watcher, gen] {
                watcher->deleteLater();
                if (gen != m_genSeq)
                    return; // 已切到新目标：结果作废
                const VideoBurn::MediaInfo info = watcher->result();
                if (info.durationMs <= 0) {
                    setPlaceholder(QStringLiteral("无法探测视频时长，预览不可用"));
                    m_caption->clear();
                    return;
                }
                startGenerate(info.durationMs, info.height);
            });
    watcher->setFuture(QtConcurrent::run([videoPath]() {
        return VideoBurn::probeMedia(videoPath);
    }));
}

// 后台 ffmpeg 直接抽帧（一次完成「截段 + 烧录 + 出帧」，无中间视频）：
// -ss 输入寻址 + 时间轴平移 srt（VideoBurn 同一套规则）；fps=5 控制帧量，
// png 输出与码率无关，preset veryfast 提速
void PreviewPanel::startGenerate(qint64 totalDurationMs, int probedHeight)
{
    // 起点 = 第一句字幕前 0.8s（看到字幕出现的瞬间），窗口 8 秒
    qint64 startMs = qMax<qint64>(0, m_firstCueMs - kFirstCueLeadMs);
    qint64 lenMs = qMin<qint64>(kPreviewLenMs, totalDurationMs - startMs);
    if (lenMs <= 0) {
        setPlaceholder(QStringLiteral("视频时长异常，预览不可用"));
        m_caption->clear();
        return;
    }
    m_previewStartMs = startMs;
    m_previewLenMs = lenMs;

    // 时间轴平移 srt：-ss 输入寻址后输出从 0 计时，不平移字幕会错位
    const QString tmpDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    const QString shiftSrt =
        VideoBurn::makeShiftedSrt(m_srtPath, startMs, tmpDir, QStringLiteral("subs_preview.srt"));
    if (shiftSrt.isEmpty()) {
        setPlaceholder(QStringLiteral("预览字幕生成失败（时间轴平移）"));
        m_caption->clear();
        return;
    }
    // 帧序列目录：清残帧后重建
    QDir dir(m_framesDir);
    dir.removeRecursively();
    if (!dir.mkpath(QStringLiteral("."))) {
        setPlaceholder(QStringLiteral("预览帧目录创建失败"));
        m_caption->clear();
        return;
    }
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty()) {
        setPlaceholder(QStringLiteral("找不到 ffmpeg，预览不可用"));
        m_caption->clear();
        return;
    }
    const QStringList args = {
        QStringLiteral("-hide_banner"), QStringLiteral("-y"),
        QStringLiteral("-ss"), VideoBurn::secondsArg(startMs),
        QStringLiteral("-t"), VideoBurn::secondsArg(lenMs),
        QStringLiteral("-i"), m_videoPath,
        QStringLiteral("-vf"),
        VideoBurn::buildBurnFilter(shiftSrt, m_font, m_fontSize, probedHeight)
            + QStringLiteral(",fps=%1").arg(kFramesPerSec),
        QStringLiteral("-q:v"), QStringLiteral("3"),
        QStringLiteral("-start_number"), QStringLiteral("0"),
        QDir(m_framesDir).absoluteFilePath(QStringLiteral("f_%03d.png")),
    };

    m_progBuf.clear();
    m_proc = new QProcess(this);
    ProcessRegistry::add(m_proc);
    const int gen = m_genSeq;
    connect(m_proc, &QProcess::readyReadStandardOutput, this, [this] {
        m_progBuf += m_proc->readAllStandardOutput();
        const qint64 us = VideoBurn::outTimeUsFromProgressBuf(m_progBuf);
        if (us >= 0 && m_previewLenMs > 0) {
            const int pct = qBound(0, static_cast<int>(us / 1000 * 100 / m_previewLenMs), 100);
            m_caption->setText(QStringLiteral("预览生成中… %1%").arg(pct));
        }
    });
    connect(m_proc, &QProcess::errorOccurred, this, [this, gen](QProcess::ProcessError e) {
        if (gen != m_genSeq || e != QProcess::FailedToStart)
            return; // 失败启动不会再发 finished，须在此收尾
        m_proc = nullptr;
        setPlaceholder(QStringLiteral("预览生成失败：ffmpeg 启动失败"));
        m_caption->clear();
    });
    connect(m_proc, &QProcess::finished, this, [this, gen](int code, QProcess::ExitStatus st) {
        if (gen != m_genSeq)
            return; // 期间用户换了目标/字体：残帧留在哈希目录，下次清
        QProcess *proc = m_proc;
        m_proc = nullptr;
        const QString errTail =
            proc ? QString::fromLocal8Bit(proc->readAllStandardError()).right(300)
                 : QString();
        if (proc)
            proc->deleteLater();
        if (st != QProcess::NormalExit || code != 0) {
            Logger::instance().warn(QStringLiteral("预览抽帧失败 code=%1：%2")
                                        .arg(code)
                                        .arg(errTail));
            setPlaceholder(QStringLiteral("预览生成失败（%1）")
                               .arg(errTail.isEmpty()
                                        ? QStringLiteral("ffmpeg 退出码 %1").arg(code)
                                        : errTail.simplified()));
            m_caption->clear();
            return;
        }
        // 收集帧序列（按文件名序 = 时间序）
        const QStringList names = QDir(m_framesDir)
                                      .entryList({QStringLiteral("f_*.png")}, QDir::Files,
                                                 QDir::Name);
        for (const QString &f : names)
            m_frames << QDir(m_framesDir).absoluteFilePath(f);
        if (m_frames.isEmpty()) {
            setPlaceholder(QStringLiteral("预览生成失败（无帧输出，该段可能无画面）"));
            m_caption->clear();
            return;
        }
        playFrames();
    });
    m_proc->start(ff, args);
    m_stack->setCurrentWidget(m_placeholder);
    setPlaceholder(QStringLiteral("预览生成中…（约数秒）"));
    m_caption->setText(QStringLiteral("预览生成中… 0%"));
}

// 帧序列循环轮播；说明行给出起点/时长/字体/字号，让"看的就是导出效果"有据可查
void PreviewPanel::playFrames()
{
    m_frameIdx = 0;
    const QPixmap pm(m_frames.first());
    if (!pm.isNull())
        m_frame->setPixmap(
            pm.scaled(m_frame->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    m_stack->setCurrentWidget(m_frame);
    m_timer->start();
    m_caption->setText(QStringLiteral("预览：%1 起 %2 秒 · 字体 %3 · 字号 %4px · "
                                      "与烧录导出同滤镜同样式")
                           .arg(fmtTime(m_previewStartMs))
                           .arg(static_cast<int>(m_previewLenMs / 1000))
                           .arg(m_font)
                           .arg(m_fontSize));
    m_placeholder->setText(QString::fromUtf8(kPlaceholderText));
}

void PreviewPanel::clear()
{
    ++m_genSeq;
    m_videoPath.clear();
    m_srtPath.clear();
    m_frames.clear();
    m_frameIdx = -1;
    m_timer->stop();
    if (m_proc) {
        m_proc->disconnect(this);
        if (m_proc->state() != QProcess::NotRunning)
            m_proc->kill();
        m_proc->deleteLater();
        m_proc = nullptr;
    }
    m_stack->setCurrentWidget(m_placeholder);
    setPlaceholder(QString::fromUtf8(kPlaceholderText));
    m_caption->clear();
}

void PreviewPanel::setPlaceholder(const QString &text)
{
    m_placeholder->setText(text);
    m_stack->setCurrentWidget(m_placeholder);
}
