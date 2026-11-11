#include "previewpanel.h"

#include "logger.h"
#include "mediautils.h"
#include "processregistry.h"
#include "theme.h"
#include "videoburner.h"

#include <QAudioOutput>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLabel>
#include <QMediaPlayer>
#include <QProcess>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QVideoWidget>
#include <QtConcurrent>

namespace {

// 预览片段长度：用户定案「实时演示烧录效果，演示时长 8 秒」——生成快（数秒级），
// 出稿即可看，观感接近实时
constexpr qint64 kPreviewLenMs = 8 * 1000;
// 片尾不足 3 秒时改为「结尾前 8 秒」（避免片段只剩个零头）
constexpr qint64 kMinTailLenMs = 3 * 1000;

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
    "处理完成后在此实时预览烧录字幕效果\n（视频时长一半处起 8 秒，与导出同字体同字号同样式）";

} // namespace

PreviewPanel::PreviewPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);

    // 占位页与视频页二选一：QVideoWidget 是原生窗口，叠 QLabel 子控件易被吞，
    // 用 QStackedWidget 切换最稳
    m_stack = new QStackedWidget(this);
    m_placeholder = new QLabel(QString::fromUtf8(kPlaceholderText), this);
    m_placeholder->setAlignment(Qt::AlignCenter);
    m_placeholder->setWordWrap(true);
    m_placeholder->setStyleSheet(
        QStringLiteral("color: #%1; background: transparent;")
            .arg(Theme::colorHint().name().mid(1)));
    m_stack->addWidget(m_placeholder);
    m_video = new QVideoWidget(this);
    m_stack->addWidget(m_video);
    m_stack->setStyleSheet(QStringLiteral(
        "QStackedWidget { border: 1px dashed #5A5A5A; border-radius: 6px; }"));
    lay->addWidget(m_stack, 1);

    m_caption = new QLabel(this);
    m_caption->setAlignment(Qt::AlignCenter);
    m_caption->setStyleSheet(
        QStringLiteral("color: #%1; background: transparent;")
            .arg(Theme::colorHint().name().mid(1)));
    lay->addWidget(m_caption);

    m_player = new QMediaPlayer(this);
    m_audio = new QAudioOutput(this);
    m_player->setAudioOutput(m_audio);
    m_player->setVideoOutput(m_video);
    // 30 秒片段循环播放（EndOfMedia → 重播）
    connect(m_player, &QMediaPlayer::mediaStatusChanged, this,
            [this](QMediaPlayer::MediaStatus st) {
                if (st == QMediaPlayer::EndOfMedia && !m_videoPath.isEmpty())
                    m_player->play();
            });
    connect(m_player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error,
                                                                 const QString &msg) {
        Logger::instance().warn(QStringLiteral("预览播放失败：") + msg);
        m_stack->setCurrentWidget(m_placeholder);
        setPlaceholder(QStringLiteral("预览播放失败：") + msg);
    });
}

PreviewPanel::~PreviewPanel()
{
    // 停生成（kill 后 ProcessRegistry 在程序退出统一补杀；残件留给哈希重建自愈）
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
    ++m_genSeq; // 作废在途探测/生成回调
    // 同视频同样式的片段本次会话已生成过（起点/时长说明仍有效）：直接播，不再重编码。
    // 注意须在改写成员前判断——换字体/字号/视频必然重生成，保证说明行与画面一致
    const bool sameTarget = (videoPath == m_videoPath && fontFamily == m_font
                             && fontSize == m_fontSize && !m_clipPath.isEmpty());
    if (sameTarget && QFileInfo::exists(m_clipPath) && !m_proc) {
        playClip();
        return;
    }
    m_videoPath = videoPath;
    m_srtPath = srtPath;
    m_font = fontFamily;
    m_fontSize = fontSize;
    m_clipPath = VideoBurn::previewClipPathFor(videoPath, fontFamily, fontSize);
    m_partPath = m_clipPath + QStringLiteral(".part");
    if (m_proc) { // 换字体/换视频：取消在途生成（finished 回调经代次守卫作废）
        m_proc->disconnect(this);
        if (m_proc->state() != QProcess::NotRunning)
            m_proc->kill();
        m_proc->deleteLater();
        m_proc = nullptr;
        QFile::remove(m_partPath);
    }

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

// 后台 ffmpeg 生成 30 秒烧录片段：输入寻址 -ss 起播快 + 时间轴平移 srt（VideoBurn
// 同一套规则）。crf 23/preset veryfast——预览重观感不重码率，生成越快越好
void PreviewPanel::startGenerate(qint64 totalDurationMs, int probedHeight)
{
    qint64 startMs = totalDurationMs / 2;
    qint64 lenMs = qMin<qint64>(kPreviewLenMs, totalDurationMs - startMs);
    if (lenMs < kMinTailLenMs) {
        startMs = qMax<qint64>(0, totalDurationMs - kPreviewLenMs);
        lenMs = totalDurationMs - startMs;
    }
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
    QFile::remove(m_partPath);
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
        QStringLiteral("-vf"), VideoBurn::buildBurnFilter(shiftSrt, m_font, m_fontSize,
                                                          probedHeight),
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-preset"), QStringLiteral("veryfast"),
        QStringLiteral("-crf"), QStringLiteral("23"),
        QStringLiteral("-c:a"), QStringLiteral("aac"),
        QStringLiteral("-movflags"), QStringLiteral("+faststart"),
        QStringLiteral("-f"), QStringLiteral("mp4"),
        QStringLiteral("-nostats"),
        QStringLiteral("-progress"), QStringLiteral("pipe:1"),
        m_partPath,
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
        if (gen != m_genSeq)
            return;
        if (e == QProcess::FailedToStart) { // 失败启动不会再发 finished，须在此收尾
            QProcess *proc = m_proc;
            m_proc = nullptr;
            if (proc) {
                proc->deleteLater();
            }
            setPlaceholder(QStringLiteral("预览生成失败：ffmpeg 启动失败"));
            m_caption->clear();
        }
    });
    connect(m_proc, &QProcess::finished, this,
            [this, gen](int code, QProcess::ExitStatus st) {
                if (gen != m_genSeq)
                    return; // 期间用户换了目标/字体：残件留给下一次清理
                QProcess *proc = m_proc;
                m_proc = nullptr;
                const QString errTail =
                    proc ? QString::fromLocal8Bit(proc->readAllStandardError()).right(300)
                         : QString();
                if (proc)
                    proc->deleteLater();
                if (st != QProcess::NormalExit || code != 0) {
                    QFile::remove(m_partPath);
                    Logger::instance().warn(
                        QStringLiteral("预览生成失败 code=%1：").arg(code) + errTail);
                    setPlaceholder(QStringLiteral("预览生成失败（%1）")
                                       .arg(errTail.isEmpty()
                                                ? QStringLiteral("ffmpeg 退出码 %1").arg(code)
                                                : errTail.simplified()));
                    m_caption->clear();
                    return;
                }
                QFile::remove(m_clipPath);
                if (!QFile::rename(m_partPath, m_clipPath)) {
                    setPlaceholder(QStringLiteral("预览生成失败（改名输出）"));
                    m_caption->clear();
                    return;
                }
                playClip();
            });
    m_proc->start(ff, args);
    m_stack->setCurrentWidget(m_placeholder);
    setPlaceholder(QStringLiteral("预览生成中…（约数秒）"));
    m_caption->setText(QStringLiteral("预览生成中… 0%"));
}

// 播放已生成的片段（循环）；说明行给出起点/时长/字体/字号，让"看的就是导出效果"有据可查
void PreviewPanel::playClip()
{
    m_player->setSource(QUrl::fromLocalFile(m_clipPath));
    m_stack->setCurrentWidget(m_video);
    m_player->play();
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
    m_clipPath.clear();
    m_partPath.clear();
    if (m_proc) {
        m_proc->disconnect(this);
        if (m_proc->state() != QProcess::NotRunning)
            m_proc->kill();
        m_proc->deleteLater();
        m_proc = nullptr;
    }
    m_player->setSource(QUrl());
    m_stack->setCurrentWidget(m_placeholder);
    setPlaceholder(QString::fromUtf8(kPlaceholderText));
    m_caption->clear();
}

void PreviewPanel::setPlaceholder(const QString &text)
{
    m_placeholder->setText(text);
    m_stack->setCurrentWidget(m_placeholder);
}
