#include "exportdialog.h"

#include "logger.h"
#include "settingsdialog.h"
#include "fontlibrary.h"
#include "denoisepreset.h"
#include "mediautils.h"
#include "subtitletypes.h"
#include "subtitlestore.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include "processregistry.h"
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSettings>
#include <QTimeEdit>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace {

// 判断两条路径是否指向同一文件。Windows 下大小写不敏感；
// 已存在的文件用 canonicalFilePath 解析 .. / 符号链接 / 盘符大小写，输出尚不存在时退化为绝对路径清洗比较。
bool sameFile(const QString &a, const QString &b)
{
    const QString ca = QFileInfo(a).canonicalFilePath();
    const QString cb = QFileInfo(b).canonicalFilePath();
    if (!ca.isEmpty() && !cb.isEmpty())
        return ca.compare(cb, Qt::CaseInsensitive) == 0;
    const QString aa = QDir::cleanPath(QFileInfo(a).absoluteFilePath());
    const QString ab = QDir::cleanPath(QFileInfo(b).absoluteFilePath());
    return aa.compare(ab, Qt::CaseInsensitive) == 0;
}

// ffmpeg filter 参数里的文件名需要转义：反斜杠换正斜杠，盘符冒号做**双层**转义——
// filtergraph 解析层先消费一层 '\:'，剩下的裸冒号会被 subtitles 滤镜自己的选项解析层
// 再切一次（实测 filename 变成 "C"、路径尾部被当成 original_size 报错），
// 因此必须写 '\\:'（实测单层必失败、双层通过）。
QString escapeFilterPath(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path.replace(QLatin1Char(':'), QStringLiteral("\\\\:"));
}

// 单引号包裹的滤镜参数值用**单层**转义：引号内的 '\\:' 会被拆成"字面反斜杠+分隔符"
// （实测 fontsdir='D\\:/...' 解析失败），'\:' 才能正确表达字面冒号。
QString escapeFilterPathQuoted(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path.replace(QLatin1Char(':'), QStringLiteral("\\:"));
}

// 把 QColor 转成 ASS 的 &HBBGGRR 颜色（libass ForceStyle 用，红蓝通道互换）
QString assColor(const QColor &c)
{
    return QStringLiteral("&H00%1%2%3")
        .arg(c.blue(), 2, 16, QLatin1Char('0'))
        .arg(c.green(), 2, 16, QLatin1Char('0'))
        .arg(c.red(), 2, 16, QLatin1Char('0'))
        .toUpper();
}

// 探测视频分辨率（烧录字幕字号按画面高度换算用）；失败返回 false
bool probeVideoSize(const QString &ff, const QString &path, int *w, int *h)
{
    QProcess p;
    p.start(ff, {QStringLiteral("-hide_banner"), QStringLiteral("-i"), path});
    const bool done = p.waitForFinished(8000);
    const QString err = QString::fromUtf8(p.readAllStandardError());
    static const QRegularExpression re(
        QStringLiteral("Stream.*Video:.*?(\\d{2,5})x(\\d{2,5})"));
    const auto m = re.match(err);
    const bool ok = done && m.hasMatch();
    if (ok && w)
        *w = m.captured(1).toInt();
    if (ok && h)
        *h = m.captured(2).toInt();
    return ok;
}

// 烧录字幕样式（force_style）：与播放器字幕设置一致（字体/字号/颜色/字重/底边距）。
// SRT 由 libass 以 PlayResY=288 渲染 → 字号/边距按画面高度等比换算；
// 无描边无阴影，贴近播放器的透明底观感。
// probedHeight 为对话框打开时后台预探测到的画面高度（<=0 时退回 720 基准）。
QString burnStyleSuffix(int probedHeight)
{
    const int refH = probedHeight > 0 ? probedHeight : 720;
    const int fontSize = qMax(6, qRound(AppSettings::subtitleFontSize() * 288.0 / refH));
    const int marginV = qMax(2, qRound(AppSettings::subtitleBottomMargin() * 288.0 / refH) + 2);
    const QString family = AppSettings::subtitleFontFamily().isEmpty()
                               ? QStringLiteral("sans-serif")
                               : AppSettings::subtitleFontFamily();
    QString suffix = QStringLiteral(":force_style='FontName=%1,FontSize=%2,PrimaryColour=%3,"
                                    "Bold=%4,Outline=0,Shadow=0,MarginV=%5'")
                         .arg(family)
                         .arg(fontSize)
                         .arg(assColor(AppSettings::subtitleTextColor()))
                         .arg(AppSettings::subtitleWeight() >= 600 ? 1 : 0)
                         .arg(marginV);
    // 内置字体只在 Qt 进程内注册，libass（ffmpeg 子进程）看不见——用 fontsdir
    // 把 tools/fonts 目录喂给它，按 FontName 匹配，确保烧录字体与设置一致
    const QString fdir = FontLibrary::fontDir();
    if (!fdir.isEmpty())
        suffix += QStringLiteral(":fontsdir='%1'").arg(escapeFilterPathQuoted(fdir));
    return suffix;
}

} // namespace

ExportDialog::ExportDialog(const QString &srcPath, qint64 durationMs, QWidget *parent)
    : QDialog(parent)
    , m_src(srcPath)
    , m_srcDurationMs(durationMs)
{
    setWindowTitle(QStringLiteral("导出视频"));
    setMinimumSize(540, 580);

    m_hasCues = SubtitleStore::instance().hasCues(srcPath);

    // 后台预探测视频分辨率：烧录字幕的字号/边距按画面高度换算，而同步 ffmpeg 探测
    // 最长 8s——不能等用户点「开始导出」时才在 GUI 线程跑。以 this 为上下文接收结果，
    // 对话框先销毁则回调自动丢弃。ffmpeg 口径与实际编码一致（设置优先，见 ensureFfmpeg），
    // 否则设置了 ffmpeg 而PATH搜不到时预探测不跑、烧录字号按 720 基准换算失真。
    QString ff = AppSettings::ffmpegPath();
    if (ff.isEmpty())
        ff = MediaUtils::findFfmpeg();
    if (!ff.isEmpty() && QFileInfo::exists(srcPath)) {
        (void)QtConcurrent::run([ff, srcPath]() {
            int w = 0, h = 0;
            const bool ok = probeVideoSize(ff, srcPath, &w, &h);
            return ok ? h : 0;
        }).then(this, [this](int probed) {
            if (probed > 0)
                m_probedHeight = probed;
        });
    }

    const QFileInfo info(srcPath);
    QString base = info.completeBaseName();
    if (base.isEmpty())
        base = QStringLiteral("output");
    m_out = info.dir().filePath(base + QStringLiteral("_enhanced.mp4"));

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(12, 12, 12, 12);
    lay->setSpacing(8);

    // ---- 源 / 输出 ----
    auto *form = new QFormLayout;
    form->addRow(QStringLiteral("源视频"),
                 new QLabel(QStringLiteral("%1（%2）")
                                .arg(info.fileName())
                                .arg(durationMs > 0
                                         ? QStringLiteral("%1 分 %2 秒")
                                               .arg(durationMs / 60000)
                                               .arg((durationMs % 60000) / 1000)
                                         : QStringLiteral("时长未知")),
                            this));
    auto *outRow = new QHBoxLayout;
    m_outEdit = new QLineEdit(m_out, this);
    auto *outBrowse = new QPushButton(QStringLiteral("浏览…"), this);
    outRow->addWidget(m_outEdit, 1);
    outRow->addWidget(outBrowse);
    form->addRow(QStringLiteral("输出文件"), outRow);
    lay->addLayout(form);

    // ---- 范围 ----
    auto *rangeBox = new QGroupBox(QStringLiteral("导出范围"), this);
    auto *rlay = new QVBoxLayout(rangeBox);
    m_allRadio = new QRadioButton(QStringLiteral("整段视频"), rangeBox);
    m_allRadio->setChecked(true);
    m_rangeRadio = new QRadioButton(QStringLiteral("自定义起止"), rangeBox);
    auto *timeRow = new QHBoxLayout;
    m_startEdit = new QTimeEdit(rangeBox);
    m_startEdit->setDisplayFormat(QStringLiteral("HH:mm:ss"));
    m_endEdit = new QTimeEdit(rangeBox);
    m_endEdit->setDisplayFormat(QStringLiteral("HH:mm:ss"));
    if (durationMs > 0) {
        const qint64 secs = durationMs / 1000;
        m_endEdit->setTime(QTime(secs / 3600 % 24, (secs % 3600) / 60, secs % 60));
    } else {
        m_endEdit->setTime(QTime(1, 0, 0));
    }
    timeRow->addWidget(new QLabel(QStringLiteral("从"), rangeBox));
    timeRow->addWidget(m_startEdit);
    timeRow->addWidget(new QLabel(QStringLiteral("到"), rangeBox));
    timeRow->addWidget(m_endEdit);
    timeRow->addStretch();
    // QTimeEdit 一天回绕（%24）：超长视频的自定义范围会与预期不符，明确提示
    if (durationMs >= 24 * 3600000LL) {
        const QString tip = QStringLiteral("该视频超过 24 小时，自定义起止时间只能表示一天以内，"
                                           "建议使用「整段视频」导出");
        m_startEdit->setToolTip(tip);
        m_endEdit->setToolTip(tip);
    }
    rlay->addWidget(m_allRadio);
    rlay->addWidget(m_rangeRadio);
    rlay->addLayout(timeRow);
    lay->addWidget(rangeBox);
    m_startEdit->setEnabled(false);
    m_endEdit->setEnabled(false);
    connect(m_allRadio, &QRadioButton::toggled, this, [this](bool on) {
        m_startEdit->setEnabled(!on);
        m_endEdit->setEnabled(!on);
    });

    // ---- 处理选项 ----
    auto *optBox = new QGroupBox(QStringLiteral("处理选项"), this);
    auto *olay = new QVBoxLayout(optBox);
    m_enhance = new QCheckBox(QStringLiteral("画质增强（OpenCV 真链重制，与播放所见一致）"), optBox);
    m_denoise = new QCheckBox(QStringLiteral("降噪（音频降噪，抑制背景噪声）"), optBox);
    m_burnSub = new QCheckBox(QStringLiteral("烧录字幕（把已有字幕写进画面）"), optBox);
    m_enhance->setToolTip(QStringLiteral("OpenCV 全分辨率逐帧重制（真链：软肩/CLAHE/运动自适应全保留），"
                                         "叠加时域降噪；效果与播放器所见一致且强于旧版滤镜串导出"));
    m_denoise->setToolTip(QStringLiteral("对音轨做降噪处理（算法与强度在 设置→通用→音频降噪），"
                                         "勾「画质增强」时降噪音轨直接进重制副本"));
    if (!m_hasCues) {
        m_burnSub->setEnabled(false);
        m_burnSub->setToolTip(QStringLiteral("当前视频还没有字幕，请先生成或导入字幕"));
    }
    olay->addWidget(m_enhance);
    olay->addWidget(m_denoise);
    olay->addWidget(m_burnSub);
    lay->addWidget(optBox);

    m_hint = new QLabel(QStringLiteral("处理依赖本机 ffmpeg。"), this);
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral("color:#9E9E9E;"));
    lay->addWidget(m_hint);

    // ---- 进度与日志 ----
    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    lay->addWidget(m_progress);
    m_status = new QLabel(QStringLiteral("就绪"), this);
    lay->addWidget(m_status);
    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMaximumHeight(150);
    m_log->setMaximumBlockCount(200);
    lay->addWidget(m_log);

    auto *btnRow = new QHBoxLayout;
    m_run = new QPushButton(QStringLiteral("开始导出"), this);
    m_cancel = new QPushButton(QStringLiteral("取消"), this);
    m_cancel->setEnabled(false);
    btnRow->addStretch();
    btnRow->addWidget(m_cancel);
    btnRow->addWidget(m_run);
    lay->addLayout(btnRow);

    connect(outBrowse, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getSaveFileName(
            this, QStringLiteral("导出到"), m_outEdit->text(),
            QStringLiteral("MP4 视频 (*.mp4);;MKV 视频 (*.mkv);;所有文件 (*)"));
        if (!f.isEmpty())
            m_outEdit->setText(f);
    });
    connect(m_run, &QPushButton::clicked, this, [this]() {
        m_out = m_outEdit->text().trimmed();
        if (m_out.isEmpty()) {
            m_status->setText(QStringLiteral("请先选择输出文件"));
            return;
        }
        if (sameFile(m_out, m_src)) {
            m_status->setText(QStringLiteral("输出文件不能与源视频相同，否则会覆盖原文件"));
            return;
        }
        // 目标文件已存在（可能是另一条视频/旧导出）→ 覆盖前确认，避免 -y 静默覆盖
        if (QFileInfo::exists(m_out)) {
            const auto btn = QMessageBox::question(
                this, QStringLiteral("覆盖确认"),
                QStringLiteral("输出文件已存在：\n%1\n\n覆盖该文件吗？")
                    .arg(QDir::toNativeSeparators(m_out)),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (btn != QMessageBox::Yes) {
                m_status->setText(QStringLiteral("已取消（目标文件已存在）"));
                return;
            }
        }
        // 输出目录存在且可写的前置检查（避免 ffmpeg 启动后才报错）
        const QDir outDir(QFileInfo(m_out).absolutePath());
        if (!outDir.exists()) {
            m_status->setText(QStringLiteral("输出目录不存在：%1")
                                  .arg(QDir::toNativeSeparators(outDir.absolutePath())));
            return;
        }
        const QString probe = outDir.filePath(QStringLiteral(".ssv_write_probe"));
        {
            QFile pf(probe);
            if (!pf.open(QIODevice::WriteOnly)) {
                m_status->setText(QStringLiteral("输出目录不可写：%1")
                                      .arg(QDir::toNativeSeparators(outDir.absolutePath())));
                return;
            }
        }
        QFile::remove(probe);
        m_log->clear();
        buildPlans();
        if (m_plans.isEmpty())
            return;
        m_run->setEnabled(false);
        m_cancel->setEnabled(true);
        m_progress->setValue(0);
        m_doneMs = 0;
        m_cancelled = false;
        m_finished = false;
        {
            const QFileInfo outInfo(m_out); // 快照起跑前状态（removeTouchedOutput 判据）
            m_outExistedAtStart = outInfo.exists();
            m_outSizeAtStart = m_outExistedAtStart ? outInfo.size() : -1;
            m_outWriteSeen = false;
        }
        startNext();
    });
    connect(m_cancel, &QPushButton::clicked, this, [this]() {
        m_cancelled = true;
        if (m_proc)
            m_proc->kill();
        if (m_pipe)
            m_pipe->cancel(); // 管线取消是异步的：finished 回调里并入状态机收尾
        m_cancel->setEnabled(false);
        m_status->setText(QStringLiteral("正在取消…"));
    });
}

// 导出进行中不允许关窗：exec 返回即析构栈对象——会杀 ffmpeg、残留临时目录与半截输出
void ExportDialog::closeEvent(QCloseEvent *event)
{
    if (m_proc || m_pipe) {
        event->ignore();
        m_status->setText(QStringLiteral("导出进行中——请先点「取消」再关闭"));
        return;
    }
    QDialog::closeEvent(event);
}

// Esc 走 reject：同样拦住"进行中"的静默中止
void ExportDialog::reject()
{
    if (m_proc || m_pipe) {
        m_status->setText(QStringLiteral("导出进行中——请先点「取消」再关闭"));
        return;
    }
    QDialog::reject();
}

bool ExportDialog::ensureFfmpeg(QString *outPath) const
{
    QString ff = AppSettings::ffmpegPath();
    if (ff.isEmpty())
        ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty()) {
        m_status->setText(QStringLiteral("未找到 ffmpeg，请在「设置」中配置路径"));
        Logger::instance().error(QStringLiteral("导出失败：未找到 ffmpeg"));
        return false;
    }
    *outPath = ff;
    return true;
}

bool ExportDialog::ensureTmpDir()
{
    cleanupTmp();
    // 统一转正斜杠：QDir::temp().filePath() 在 Windows 会拼出反斜杠混排路径，
    // concat demuxer 里反斜杠是转义字符，会导致 list 里找不到段文件而误走重编码回退
    m_tmpDir = QDir::fromNativeSeparators(
        QDir::temp().filePath(QStringLiteral("smartstudy_export_%1")
                                  .arg(QString::number(QDateTime::currentMSecsSinceEpoch()))));
    return QDir().mkpath(m_tmpDir);
}

void ExportDialog::cleanupTmp()
{
    if (!m_tmpDir.isEmpty()) {
        QDir(m_tmpDir).removeRecursively();
        m_tmpDir.clear();
    }
}

QString ExportDialog::makeSubtitleFile(qint64 startShiftMs) const
{
    const QVector<Subtitle::Cue> all = SubtitleStore::instance().cues(m_src);
    // 导出片段用了 -ss 输入寻址，输出时间轴从 0 开始；
    // 烧录字幕必须同步平移，否则截取范围内的字幕会错位（显示成原始绝对时间）
    QVector<Subtitle::Cue> cues;
    cues.reserve(all.size());
    for (const Subtitle::Cue &c : all) {
        if (c.end <= startShiftMs)
            continue; // 完全落在截取点之前
        Subtitle::Cue n = c;
        n.start = qMax<qint64>(0, c.start - startShiftMs);
        n.end = qMax<qint64>(1, c.end - startShiftMs);
        cues.append(n);
    }
    if (cues.isEmpty())
        return QString();
    const QString path = m_tmpDir + QStringLiteral("/subs.srt");
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(Subtitle::toSrt(cues));
        return path;
    }
    return QString();
}

void ExportDialog::buildPlans()
{
    m_plans.clear();
    m_step = 0;
    m_hasFallback = false;
    m_fallbackUsed = false;
    m_fallbackPlan = Plan();

    QString ff;
    if (!ensureFfmpeg(&ff))
        return;

    const bool custom = m_rangeRadio->isChecked();
    const qint64 startMs = custom ? m_startEdit->time().msecsSinceStartOfDay() : 0;
    qint64 endMs = m_srcDurationMs > 0 ? m_srcDurationMs : qint64(1) << 62;
    if (custom) {
        endMs = m_endEdit->time().msecsSinceStartOfDay();
        if (endMs <= startMs) {
            m_status->setText(QStringLiteral("结束时间需晚于开始时间"));
            return;
        }
        if (m_srcDurationMs > 0) {
            endMs = qMin(endMs, m_srcDurationMs);
            if (startMs >= m_srcDurationMs) {
                m_status->setText(QStringLiteral("开始时间超出视频时长"));
                return;
            }
        }
    }

    const bool burn = m_burnSub->isChecked() && m_hasCues;
    if (burn && !ensureTmpDir()) {
        m_status->setText(QStringLiteral("创建临时目录失败（%TEMP% 不可写或磁盘已满？）"));
        Logger::instance().error(QStringLiteral("导出失败：临时目录创建失败 %1").arg(m_tmpDir));
        return;
    }

    // 滤镜分两条链：vf 处理画面（画质增强/烧录字幕），af 处理声音（降噪 afftdn）。
    // vfBurn = 仅烧录字幕（管线真链重制的编码侧）——增强由管线 OpenCV 真链逐帧做，
    // 编码端再叠近似增强链会双重应用（画质审计 Bug1，2026-11-16 修）；近似链只留给
    // 管线失败的兜底重编码（此时无真链，近似链是唯一增强手段）
    QStringList vf;
    QStringList vfBurn;
    QStringList af;
    if (m_enhance->isChecked()) {
        // 导出联动：优先用播放器当前生效参数的等价滤镜串（智能模式=Agent 锁定参数，
        // 手动模式=四段滑杆），与用户播放时看到的画面一致；无可用参数退回内置默认增强
        const QString chain = m_enhanceChainProvider ? m_enhanceChainProvider() : QString();
        vf << (chain.isEmpty() ? QStringLiteral("eq=contrast=1.12:saturation=1.32") : chain);
    }
    if (m_denoise->isChecked())
        af << DenoisePreset::buildDenoiseChain(); // 统一降噪链（标准/AI 档 + 强度 + 带宽前置）
    if (burn) {
        // 按自定义范围平移时间轴（整段导出从 0 起始）
        const QString srt = makeSubtitleFile(custom ? startMs : 0);
        if (!srt.isEmpty()) {
            const QString sub =
                QStringLiteral("subtitles=%1%2")
                    .arg(escapeFilterPath(srt), burnStyleSuffix(m_probedHeight)); // 样式与播放一致
            vf << sub;
            vfBurn << sub;
        } else {
            // 明确勾了烧录但没产出字幕文件（范围内无有效 cue/临时写入失败）：如实告知，
            // 不静默产出无字幕的"成功"成片
            const QString warn = QStringLiteral("烧录字幕：范围内没有可用的字幕条目，本次导出不含字幕");
            m_status->setText(warn);
            m_log->appendPlainText(warn);
            Logger::instance().warn(QStringLiteral("导出：%1（%2）").arg(warn, m_src));
        }
    }

    QString mergeSrc = m_src;

    // ---- 最终写出 ----
    // 两条路：① 勾了画质增强 → Remaster 管线（OpenCV 真链逐帧，NVENC 编码，所见即所得）；
    //   ② 普通 ffmpeg 重编码/复制（旧路径不变）。
    // 视频滤镜非空才重编码视频；只有音频滤镜时视频流直接复制（快且无损）。
    // 注意 -vf 绝不能带空串：ffmpeg 会报 "No filters specified"（自定义时间段必失败的老 bug）。
    const bool usePipe = m_enhance->isChecked();
    const bool needsRangeCut = custom;
    const bool plainCopy = !usePipe && vf.isEmpty() && af.isEmpty() && !needsRangeCut;

    // 旧 ffmpeg 路径（未勾增强/AI段）与兼容回退共用的参数构造
    auto encodeArgs = [this, &vf, &af, startMs, endMs](const QString &src, bool withRange,
                                                       bool forceReencode) -> QStringList {
        QStringList a{QStringLiteral("-y")};
        if (withRange) {
            a << QStringLiteral("-ss") << QString::number(startMs / 1000.0, 'f', 3)
              << QStringLiteral("-i") << src
              << QStringLiteral("-t") << QString::number((endMs - startMs) / 1000.0, 'f', 3);
        } else {
            a << QStringLiteral("-i") << src;
        }
        if (!vf.isEmpty())
            a << QStringLiteral("-vf") << vf.join(QLatin1Char(','));
        if (!af.isEmpty())
            a << QStringLiteral("-af") << af.join(QLatin1Char(','));
        const bool encodeVideo = forceReencode || !vf.isEmpty();
        if (encodeVideo) {
            a << QStringLiteral("-c:v") << QStringLiteral("libx264")
              << QStringLiteral("-preset") << QStringLiteral("veryfast")
              << QStringLiteral("-crf") << QStringLiteral("20")
              << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p");
        } else {
            a << QStringLiteral("-c:v") << QStringLiteral("copy");
        }
        const bool encodeAudio = forceReencode || !af.isEmpty();
        if (encodeAudio) {
            a << QStringLiteral("-c:a") << QStringLiteral("aac")
              << QStringLiteral("-b:a") << QStringLiteral("192k");
        } else {
            a << QStringLiteral("-c:a") << QStringLiteral("copy");
        }
        a << QStringLiteral("-movflags") << QStringLiteral("+faststart") << m_out;
        return a;
    };

    Plan fin;
    if (usePipe) {
        // ---- 管线最终步：请求在 buildPlans 组装好，startNext→startPipelineStep 执行 ----
        fin.pipeline = true;
        m_pipeReq = Remaster::Request();
        m_pipeReq.sourcePath = mergeSrc;
        m_pipeReq.outputPath = m_out;
        m_pipeReq.nlmeansDenoise = AppSettings::remasterNlmeansOn(); // GPU 精降噪（工具不可用自动跳过）
        if (needsRangeCut) {
            m_pipeReq.startSec = startMs / 1000.0;
            m_pipeReq.endSec = endMs / 1000.0;
        }
        m_pipeReq.enhance = m_enhance->isChecked();
        if (m_pipeReq.enhance) {
            if (m_enhanceParamsProvider && m_enhanceParamsProvider().anyOn()) {
                m_pipeReq.fx = m_enhanceParamsProvider(); // 播放器当前生效参数（所见即所得）
            } else {
                m_pipeReq.fxAgentDriven = true; // 无可用参数：管线内 Agent 全片自动调参
            }
            m_pipeReq.temporalDenoise = AppSettings::remasterTemporalOn();
            m_pipeReq.temporalStrength = AppSettings::remasterTemporalStrength() / 100.0;
        }
        m_pipeReq.encodeVf = vfBurn.join(QLatin1Char(',')); // 仅字幕落编码侧（防双重增强）
        m_pipeReq.encodeAf = af.join(QLatin1Char(',')); // 音频降噪链
        m_pipeReq.nvenc = true;
        fin.label = QStringLiteral("真链重制输出");
        // 管线失败的兜底：近似链（OpenCV 实时链参数 + 同样的 vf/af）从源重编码一次。
        // 不补的话管线一失败（盘满/编码器中途异常）整单直接报失败
        if (!m_hasFallback) {
            m_fallbackPlan.args = encodeArgs(m_src, needsRangeCut, true);
            m_fallbackPlan.label = QStringLiteral("兼容模式：从源重编码输出");
            m_fallbackPlan.weightMs = needsRangeCut ? endMs - startMs : m_srcDurationMs;
            m_hasFallback = true;
        }
        m_log->appendPlainText(
            QStringLiteral("重制方式：OpenCV 真链逐帧%1（编码：%2）")
                .arg(m_pipeReq.enhance ? QStringLiteral(" + 增强/时域") : QString())
                .arg(Remaster::nvencAvailable() ? QStringLiteral("NVENC")
                                                : QStringLiteral("libx264（NVENC 不可用）")));
    } else if (plainCopy) {
        fin.args = {QStringLiteral("-y"), QStringLiteral("-i"), mergeSrc,
                    QStringLiteral("-c"), QStringLiteral("copy"),
                    QStringLiteral("-movflags"), QStringLiteral("+faststart"), m_out};
        fin.label = QStringLiteral("复制输出");
        // 直接复制可能因源编码与 MP4 不兼容而失败（如 WMV/部分 AVI/特殊音轨）→ 重编码兜底
        if (!m_hasFallback) {
            m_fallbackPlan.args = encodeArgs(m_src, false, true);
            m_fallbackPlan.label = QStringLiteral("兼容模式：重新编码输出");
            m_fallbackPlan.weightMs = m_srcDurationMs;
            m_hasFallback = true;
        }
    } else {
        fin.args = encodeArgs(mergeSrc, needsRangeCut, false);
        if (needsRangeCut && vf.isEmpty() && !af.isEmpty())
            fin.label = QStringLiteral("音频处理输出（画面流复制）");
        else
            fin.label = vf.isEmpty() ? QStringLiteral("音频处理输出") : QStringLiteral("编码输出");
        // 最终步失败兜底：带同样滤镜链从源一次性重编码（强制编码）。
        // 仅失败时才跑，正常路径零开销。
        if (!m_hasFallback) {
            m_fallbackPlan.args = encodeArgs(m_src, needsRangeCut, true);
            m_fallbackPlan.label = QStringLiteral("兼容模式：从源重编码输出");
            m_fallbackPlan.weightMs = needsRangeCut ? endMs - startMs : m_srcDurationMs;
            m_hasFallback = true;
        }
    }
    // 进度按输出媒体时长估算
    fin.weightMs = needsRangeCut ? endMs - startMs : m_srcDurationMs;
    m_plans.append(fin);

    // 范围裁剪但画面流走复制：-ss 输入寻址只能对齐到最近关键帧，开头会带 ≤GOP 的出入——透明化告知
    if (needsRangeCut && vf.isEmpty()) {
        const QString tip = QStringLiteral(
            "提示：自定义范围在画面流复制模式下，起点将按最近关键帧对齐"
            "（可能比所选时间提前约 0.5~2 秒）。如需严格精确，请勾选「画质增强」或「烧录字幕」（将重编码画面）。");
        m_log->appendPlainText(tip);
        Logger::instance().info(tip);
    }

    m_totalMs = 0;
    for (const Plan &p : m_plans)
        m_totalMs += p.weightMs;

    if (!vf.isEmpty())
        m_log->appendPlainText(QStringLiteral("视频滤镜：%1").arg(vf.join(QLatin1Char(','))));
    if (!af.isEmpty())
        m_log->appendPlainText(QStringLiteral("音频滤镜：%1").arg(af.join(QLatin1Char(','))));
}

void ExportDialog::startNext()
{
    if (m_cancelled || m_finished)
        return;
    if (m_step >= m_plans.size()) {
        finishSuccess();
        return;
    }
    QString ff = AppSettings::ffmpegPath();
    if (ff.isEmpty())
        ff = MediaUtils::findFfmpeg();

    const Plan &p = m_plans.at(m_step);
    m_status->setText(p.label);
    m_log->appendPlainText(p.label);
    m_errBuf.clear();
    // 最后一步才是写出 m_out 的一步：开跑后才允许取消/失败时清理半截输出
    //（此前任意一步失败就无条件删 m_out，会误删上一次成功导出的成片——红队复审 2026-10-14）
    m_outTouched = (m_step == m_plans.size() - 1);

    // 管线步骤（真链增强）：不走 ffmpeg QProcess，交给重制管线
    if (p.pipeline) {
        startPipelineStep();
        return;
    }

    // 注意 prepend 是"后插的排前面"：依次 prepend(-progress/pipe:1/-hide_banner) 会得到
    // "pipe:1 -progress" 的错序，ffmpeg 把 pipe:1 当输入文件而报错——必须按正确顺序拼接
    QStringList args;
    args << QStringLiteral("-hide_banner")
         << QStringLiteral("-progress") << QStringLiteral("pipe:1")
         << p.args;

    if (m_proc) {
        m_proc->deleteLater();
        m_proc = nullptr;
    }
    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus) { onFinished(code); });
    // FailedToStart 不发 finished（Qt 文档化行为）：不在此收尾则状态机永久卡死、
    // 「取消」也救不回来（kill 一个 NotRunning 进程是空操作）。范式同 silencedetector。
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart)
            return;
        m_errBuf = QByteArrayLiteral("ffmpeg 无法启动（路径不可执行或缺少运行库）");
        onFinished(-1);
    });
    connect(m_proc, &QProcess::readyReadStandardOutput, this, [this]() {
        const QByteArray data = m_proc->readAllStandardOutput();
        const QRegularExpression re(QStringLiteral("out_time_us=(-?\\d+)"));
        QRegularExpressionMatchIterator it = re.globalMatch(QString::fromUtf8(data));
        qint64 last = -1;
        while (it.hasNext())
            last = it.next().captured(1).toLongLong();
        if (last >= 0)
            m_outWriteSeen = true; // 见过进度=ffmpeg 已打开并截断了输出（faststart 终局
                                   // 位移期死亡时尺寸可能恰好等于旧成片，此标志防误保留）
        if (last < 0 || m_step >= m_plans.size())
            return;
        const qint64 curMs = last / 1000;
        if (m_totalMs > 0) {
            const qint64 passed = m_doneMs + curMs;
            m_progress->setValue(int(passed * 100.0 / m_totalMs + 0.5));
        }
        const qint64 w = m_plans.at(m_step).weightMs;
        if (w > 0) {
            m_status->setText(QStringLiteral("%1 … %2%")
                                  .arg(m_plans.at(m_step).label)
                                  .arg(qMin<int>(100, int(curMs * 100.0 / w + 0.5))));
        }
    });
    connect(m_proc, &QProcess::readyReadStandardError, this, [this]() {
        m_errBuf.append(m_proc->readAllStandardError());
        if (m_errBuf.size() > 64 * 1024)
            m_errBuf.remove(0, m_errBuf.size() - 64 * 1024);
    });

    m_proc->start(ff, args);
    // FailedToStart 会在上面同步重入 onFinished（清 m_proc/可能已切 fallback）：直接返回，
    // 否则下面的 ProcessRegistry::add 与对 p 的引用都踩在被重入改写的状态上
    if (!m_proc)
        return;
    ProcessRegistry::add(m_proc);
}

// 管线步骤：真链增强的离线重制。进度并入步骤状态机；
// 失败经 onFinished(-22) 走统一的兼容回退分支（近似滤镜链重编码兜底）。
void ExportDialog::startPipelineStep()
{
    if (m_pipe) {
        m_pipe->deleteLater();
        m_pipe = nullptr;
    }
    m_pipe = new Remaster::Pipeline(this);
    connect(m_pipe, &Remaster::Pipeline::progress, this, [this](int pct, const QString &stage) {
        if (m_step >= m_plans.size())
            return;
        const qint64 w = m_plans.at(m_step).weightMs;
        m_status->setText(QStringLiteral("%1 … %2%").arg(stage).arg(qBound(0, pct, 100)));
        // 管线只写 .part、从不碰 m_out（.part 由管线自己清理）——不能置 m_outWriteSeen，
        // 否则取消/失败时 removeTouchedOutput 会把目标路径上的旧成片误删
        if (m_totalMs > 0 && w > 0)
            m_progress->setValue(int((m_doneMs + w * qBound(0, pct, 100) / 100.0) * 100.0
                                         / m_totalMs
                                     + 0.5));
    });
    connect(m_pipe, &Remaster::Pipeline::finished, this, [this](bool ok, const QString &err) {
        if (m_pipe) {
            m_pipe->deleteLater();
            m_pipe = nullptr;
        }
        m_errBuf = err.toUtf8();
        onFinished(ok ? 0 : -22); // 成败都并入步骤状态机（失败→兼容回退）
    });
    m_pipe->setRequest(m_pipeReq);
    m_pipe->start();
}

// 仅当 ffmpeg 本次确实写过目标文件才删半截输出。判据（任一即删）：
// ① 本步已见 out_time_us 进度输出——进度只在输出被打开截断后产生，faststart 终局
//    位移期死亡时尺寸可能恰好等于旧成片（同参重导出尺寸可复现），此标志最可靠；
// ② 起跑前不存在（新建）；③ 尺寸与起跑快照不同（截断重写中途死亡）。
// 不用 mtime：时钟回拨/网络盘时钟偏斜会让 mtime 判据双向失效。
// m_outTouched 只说明"最终步已开跑"：回退模式 ffmpeg 打开输入即死（零进度）时
// 输出根本没被创建/截断，目标路径上的旧成片必须保留。
void ExportDialog::removeTouchedOutput()
{
    if (!m_outTouched)
        return;
    const QFileInfo info(m_out);
    if (!info.exists())
        return;
    if (m_outWriteSeen || !m_outExistedAtStart || info.size() != m_outSizeAtStart)
        QFile::remove(m_out);
}

void ExportDialog::onFinished(int code)
{
    // 本步进程已结束（无论成败）：清引用，让 closeEvent 的"进行中"守卫恢复准许关窗
    if (m_proc) {
        m_proc->deleteLater();
        m_proc = nullptr;
    }
    if (m_cancelled || m_finished) {
        if (m_cancelled) {
            m_status->setText(QStringLiteral("已取消"));
            m_log->appendPlainText(QStringLiteral("导出已取消"));
        }
        // 半截输出文件不可播（mp4 缺 moov）：仅当本次最终步已开写过才删——
        // 无条件删会误删目标路径上既有的有效成片（红队复审 2026-10-14）
        removeTouchedOutput();
        cleanupTmp();
        m_run->setEnabled(true);
        m_cancel->setEnabled(false);
        return;
    }
    if (code != 0) {
        // 主路径（流复制/快速截段）失败：自动转兼容模式重编码一次，很多源编码问题可自愈
        if (m_hasFallback && !m_fallbackUsed) {
            m_fallbackUsed = true;
            const QString err = QString::fromUtf8(m_errBuf).trimmed();
            m_log->appendPlainText(
                QStringLiteral("上一步失败（退出码 %1），自动改用兼容模式（重新编码）重试…").arg(code));
            Logger::instance().warn(QStringLiteral("导出主路径失败，转重编码回退：%1")
                                        .arg(err.right(200)));
            m_plans.clear();
            m_plans.append(m_fallbackPlan);
            m_step = 0;
            m_doneMs = 0;
            m_totalMs = qMax<qint64>(1, m_fallbackPlan.weightMs);
            m_progress->setValue(0);
            startNext();
            return;
        }
        m_finished = true;
        const QString err = QString::fromUtf8(m_errBuf).trimmed();
        m_status->setText(QStringLiteral("导出失败（退出码 %1）").arg(code));
        m_log->appendPlainText(err.isEmpty() ? QStringLiteral("ffmpeg 无错误输出")
                                              : err.right(800));
        Logger::instance().error(QStringLiteral("导出失败：%1").arg(err.right(300)));
        removeTouchedOutput(); // 失败的半截输出不可播，仅限本次已开写的情况才清
        cleanupTmp();
        m_run->setEnabled(true);
        m_cancel->setEnabled(false);
        return;
    }
    if (m_step < m_plans.size())
        m_doneMs += m_plans.at(m_step).weightMs;
    ++m_step;
    startNext();
}

void ExportDialog::finishSuccess()
{
    m_finished = true;
    cleanupTmp();
    m_progress->setValue(100);
    m_status->setText(QStringLiteral("导出完成"));
    m_log->appendPlainText(QStringLiteral("已导出：%1").arg(m_out));
    Logger::instance().info(QStringLiteral("导出完成：%1").arg(m_out));
    m_run->setEnabled(true);
    m_cancel->setEnabled(false);
}
