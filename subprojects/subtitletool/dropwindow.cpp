#include "dropwindow.h"

#include "apidialog.h"
#include "fontlibrary.h"
#include "logger.h"
#include "theme.h"
#include "videoburner.h"

#include <QDesktopServices>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QListWidget>
#include <QMimeData>
#include <QSettings>
#include <QStatusBar>
#include <QUrl>
#include <QVBoxLayout>
#include <QDir>

namespace {

// 拖放时接受的媒体扩展名（argv 入口不做过滤：显式传入视为有意为之，交给管线快败）
bool looksLikeVideo(const QString &path)
{
    static const QStringList kExts = {
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"),
        QStringLiteral("flv"), QStringLiteral("mov"), QStringLiteral("wmv"),
        QStringLiteral("ts"),  QStringLiteral("webm"), QStringLiteral("m4v"),
        QStringLiteral("mpg"), QStringLiteral("mpeg"), QStringLiteral("hevc"),
    };
    return kExts.contains(QFileInfo(path).suffix().toLower());
}

// 成稿 srt 的约定位置（与管线 srtPathFor 同规则）：视频同目录同名
QString srtSiblingPath(const QString &videoPath)
{
    const QFileInfo fi(videoPath);
    return QDir(fi.absolutePath()).absoluteFilePath(fi.completeBaseName()
                                                    + QStringLiteral(".srt"));
}

} // namespace

DropWindow::DropWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_pipeline(new SubtitlePipeline(this))
{
    setWindowTitle(QStringLiteral("知映字幕 — 拖入视频，自动生成 AI 优化字幕"));
    resize(720, 680);
    setAcceptDrops(true);
    setStyleSheet(Theme::appStylesheet()); // 与主程序同一套深色主题

    auto *central = new QWidget(this);
    setCentralWidget(central);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    // 语言选择行：识别语言 + 译文语言（都存子项目自己的配置命名空间，与知映主程序无关）
    auto *langRow = new QHBoxLayout();
    m_sourceCombo = new QComboBox(this);
    m_sourceCombo->addItem(QStringLiteral("自动检测"), QStringLiteral("auto"));
    m_sourceCombo->addItem(QStringLiteral("中文"), QStringLiteral("zh"));
    m_sourceCombo->addItem(QStringLiteral("English"), QStringLiteral("en"));
    m_sourceCombo->addItem(QStringLiteral("日本語"), QStringLiteral("ja"));
    m_sourceCombo->addItem(QStringLiteral("한국어"), QStringLiteral("ko"));
    m_targetCombo = new QComboBox(this);
    m_targetCombo->addItem(QStringLiteral("中文"), QStringLiteral("zh"));
    m_targetCombo->addItem(QStringLiteral("English"), QStringLiteral("en"));
    m_targetCombo->addItem(QStringLiteral("日本語"), QStringLiteral("ja"));
    m_targetCombo->addItem(QStringLiteral("한국어"), QStringLiteral("ko"));
    m_targetCombo->addItem(QStringLiteral("关闭（单语）"), QStringLiteral("off"));
    langRow->addWidget(new QLabel(QStringLiteral("识别语言"), this));
    langRow->addWidget(m_sourceCombo);
    langRow->addStretch(1);
    langRow->addWidget(new QLabel(QStringLiteral("译文语言"), this));
    langRow->addWidget(m_targetCombo);
    layout->addLayout(langRow);

    // 持久化（子项目独立命名空间，见 main.cpp）：识别语言 = asr/language
    //（SenseVoice 引擎按窗读取），译文语言 = subtool/targetLang
    const QSettings settings;
    const QString srcLang = settings.value(QStringLiteral("asr/language"),
                                           QStringLiteral("auto")).toString();
    const QString tgtLang = settings.value(QStringLiteral("subtool/targetLang"),
                                           QStringLiteral("zh")).toString();
    m_sourceCombo->setCurrentIndex(qMax(0, m_sourceCombo->findData(srcLang)));
    m_targetCombo->setCurrentIndex(qMax(0, m_targetCombo->findData(tgtLang)));
    m_pipeline->setTargetLang(m_targetCombo->currentData().toString());
    connect(m_sourceCombo, &QComboBox::currentIndexChanged, this, [this] {
        QSettings s;
        s.setValue(QStringLiteral("asr/language"), m_sourceCombo->currentData().toString());
    });
    connect(m_targetCombo, &QComboBox::currentIndexChanged, this, [this] {
        const QString code = m_targetCombo->currentData().toString();
        QSettings s;
        s.setValue(QStringLiteral("subtool/targetLang"), code);
        m_pipeline->setTargetLang(code);
    });

    // 拖放提示区（虚线框；压缩为小高度——主区域让给烧录预览，文件列表紧贴其下）
    m_hint = new QLabel(
        QStringLiteral("把视频文件拖到这里（可多选），或点击下方「选择视频」。\n"
                       "默认把 AI 优化后的字幕烧进视频（输出模式可切换仅导出 .srt）。"));
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral(
        "QLabel { border: 1px dashed #5A5A5A; border-radius: 6px; padding: 8px 10px;"
        " color: #B0B0B0; }"));
    layout->addWidget(m_hint);

    // 文件队列（压缩在上部：约 4 行可见，超出滚动；点已完成行可查看该视频的预览）
    m_list = new QListWidget(this);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setAlternatingRowColors(true);
    m_list->setMaximumHeight(110);
    layout->addWidget(m_list);

    // 烧录效果预览（主区域）：文件完成后自动展示，点「✓ 完成」行可切换
    m_preview = new PreviewPanel(this);
    layout->addWidget(m_preview, 1);

    // 阶段 + 进度
    m_stageLabel = new QLabel(QStringLiteral("待处理"));
    layout->addWidget(m_stageLabel);
    m_bar = new QProgressBar(this);
    m_bar->setRange(0, 100);
    m_bar->setValue(0);
    m_bar->setTextVisible(true);
    layout->addWidget(m_bar);

    // 结果（含输出路径）
    m_resultLabel = new QLabel(this);
    m_resultLabel->setWordWrap(true);
    m_resultLabel->setForegroundRole(QPalette::BrightText);
    layout->addWidget(m_resultLabel);

    // 输出选项行：模式（烧录=默认 / 仅 srt）+ 烧录字体/字号（主项目 FontLibrary 免费可
    // 商用白名单，内置思源黑体开箱即用；改动即时生效并刷新预览）
    auto *optRow = new QHBoxLayout();
    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(QStringLiteral("烧录字幕视频"), QStringLiteral("burn"));
    m_modeCombo->addItem(QStringLiteral("仅导出 srt 字幕"), QStringLiteral("srt"));
    m_fontCombo = new QComboBox(this);
    const QStringList families = FontLibrary::safeFamilies();
    m_fontCombo->addItems(families);
    m_sizeSpin = new QSpinBox(this);
    m_sizeSpin->setRange(6, 72);
    m_sizeSpin->setValue(22);
    m_sizeSpin->setToolTip(QStringLiteral("烧录字幕字号（画面基准 px，实际按视频分辨率等比换算）"));
    optRow->addWidget(new QLabel(QStringLiteral("输出"), this));
    optRow->addWidget(m_modeCombo);
    optRow->addSpacing(16);
    optRow->addWidget(new QLabel(QStringLiteral("烧录字体"), this));
    optRow->addWidget(m_fontCombo);
    optRow->addSpacing(16);
    optRow->addWidget(new QLabel(QStringLiteral("字号"), this));
    optRow->addWidget(m_sizeSpin);
    optRow->addStretch(1);
    layout->addLayout(optRow);

    const QSettings settingsOut;
    const QString outMode = settingsOut.value(QStringLiteral("subtool/outputMode"),
                                              QStringLiteral("burn")).toString();
    m_modeCombo->setCurrentIndex(m_modeCombo->findData(outMode) < 0 ? 0
                                                                    : m_modeCombo->findData(outMode));
    m_pipeline->setOutputMode(m_modeCombo->currentData().toString() == QStringLiteral("burn"));
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this] {
        const bool burn = m_modeCombo->currentData().toString() == QStringLiteral("burn");
        QSettings s;
        s.setValue(QStringLiteral("subtool/outputMode"), m_modeCombo->currentData().toString());
        m_pipeline->setOutputMode(burn);
    });

    // 字体初值：旧配置值不在白名单时临时插入兼容（与主程序字体页同做法）；默认内置字体
    const QString savedFont = QSettings().value(QStringLiteral("subtool/burnFont"),
                                                FontLibrary::defaultFamily()).toString();
    if (!savedFont.isEmpty() && m_fontCombo->findText(savedFont) < 0)
        m_fontCombo->addItem(savedFont);
    if (!savedFont.isEmpty())
        m_fontCombo->setCurrentIndex(m_fontCombo->findText(savedFont));
    else if (m_fontCombo->count() > 0)
        m_fontCombo->setCurrentIndex(0);
    m_pipeline->setBurnFont(m_fontCombo->currentText());
    connect(m_fontCombo, &QComboBox::currentIndexChanged, this, [this] {
        const QString family = m_fontCombo->currentText();
        QSettings s;
        s.setValue(QStringLiteral("subtool/burnFont"), family);
        m_pipeline->setBurnFont(family);
        // 已有预览目标：换字体立即重新生成预览（即改即见，预览=成品效果）
        requestPreviewIfAny();
    });

    // 字号：主程序口径默认 22，烧录/预览时按画面高度等比换算；改动即时刷新预览
    const int savedSize = QSettings().value(QStringLiteral("subtool/burnFontSize"), 22).toInt();
    m_sizeSpin->setValue(qBound(6, savedSize, 72));
    m_pipeline->setBurnFontSize(m_sizeSpin->value());
    connect(m_sizeSpin, &QSpinBox::valueChanged, this, [this] {
        QSettings s;
        s.setValue(QStringLiteral("subtool/burnFontSize"), m_sizeSpin->value());
        m_pipeline->setBurnFontSize(m_sizeSpin->value());
        requestPreviewIfAny();
    });

    // 操作按钮行
    auto *btnRow = new QHBoxLayout();
    m_chooseBtn = new QPushButton(QStringLiteral("选择视频…"), this);
    m_cancelBtn = new QPushButton(QStringLiteral("取消当前"), this);
    m_clearBtn = new QPushButton(QStringLiteral("清空排队"), this);
    auto *apiBtn = new QPushButton(QStringLiteral("API 设置…"), this);
    m_folderBtn = new QPushButton(QStringLiteral("打开输出文件夹"), this);
    btnRow->addWidget(m_chooseBtn);
    btnRow->addWidget(m_cancelBtn);
    btnRow->addWidget(m_clearBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(apiBtn);
    btnRow->addWidget(m_folderBtn);
    layout->addLayout(btnRow);

    connect(m_chooseBtn, &QPushButton::clicked, this, &DropWindow::chooseFiles);
    connect(m_cancelBtn, &QPushButton::clicked, this, [this] { m_pipeline->cancelCurrent(); });
    connect(m_clearBtn, &QPushButton::clicked, this, &DropWindow::clearPendingRows);
    connect(m_folderBtn, &QPushButton::clicked, this, &DropWindow::openOutputFolder);
    // 在线 API 配置（OpenAI 兼容）：校对/翻译共用；管线每次请求现读设置，保存即生效
    connect(apiBtn, &QPushButton::clicked, this, [this] {
        ApiDialog d(this);
        if (d.exec() == QDialog::Accepted)
            statusBar()->showMessage(QStringLiteral("在线 API 配置已保存"), 5000);
    });

    // ---- 管线信号 → 界面刷新 ----
    connect(m_pipeline, &SubtitlePipeline::fileStarted, this, [this](const QString &p) {
        const int row = rowFor(p);
        if (row >= 0)
            setRowState(row, QStringLiteral("处理中"), Theme::colorAccent());
        m_bar->setRange(0, 0); // 忙碌指示（不确定进度）
        m_bar->setValue(0);
        m_stageLabel->setText(QFileInfo(p).fileName() + QStringLiteral("　准备中…"));
        updateButtons();
    });
    connect(m_pipeline, &SubtitlePipeline::fileStage, this,
            [this](const QString &p, const QString &text) {
                m_stageLabel->setText(QFileInfo(p).fileName() + QStringLiteral("　") + text);
            });
    connect(m_pipeline, &SubtitlePipeline::fileProgress, this,
            [this](const QString &, int percent) {
                if (percent < 0) {
                    m_bar->setRange(0, 0);
                } else {
                    m_bar->setRange(0, 100);
                    m_bar->setValue(percent);
                }
            });
    connect(m_pipeline, &SubtitlePipeline::fileNote, this,
            [this](const QString &, const QString &note) {
                statusBar()->showMessage(note, 10000);
            });
    connect(m_pipeline, &SubtitlePipeline::fileFinished, this,
            [this](const QString &p, bool ok, const QString &msg, const QString &srt,
                   const QString &videoOut) {
                const bool cancelled = msg.contains(QStringLiteral("已取消"));
                const int row = rowFor(p);
                if (row >= 0) {
                    const QColor color =
                        ok ? Theme::colorSuccess()
                           : (cancelled ? Theme::colorWarning() : Theme::colorDanger());
                    setRowState(row,
                                ok ? QStringLiteral("✓ 完成")
                                   : (cancelled ? QStringLiteral("已取消") : QStringLiteral("✗ 失败")),
                                color);
                }
                if (ok) {
                    m_lastSrtPath = srt;
                    // 烧录模式主产物是视频；仅 srt 模式（或烧录被取消）只报字幕路径
                    if (!videoOut.isEmpty())
                        m_resultLabel->setText(msg + QStringLiteral("\n输出：") + videoOut
                                               + QStringLiteral("\n字幕：") + srt);
                    else
                        m_resultLabel->setText(msg + QStringLiteral("\n输出：") + srt);
                    // 队列空闲才自动预览：批量处理时逐个生成预览片段太浪费，空闲时看最新成果
                    if (!m_pipeline->isBusy() && m_pipeline->pendingCount() == 0)
                        requestPreview(p);
                } else {
                    m_resultLabel->setText(msg);
                }
                if (!m_pipeline->isBusy()) {
                    m_bar->setRange(0, 100);
                    m_bar->setValue(ok ? 100 : 0);
                    m_stageLabel->setText(m_pipeline->pendingCount() > 0
                                              ? QStringLiteral("下一个…")
                                              : QStringLiteral("待处理"));
                }
                updateButtons();
            });
    // 成稿 srt 一写出就立即预览（实时演示烧录效果）：不等全片烧录完成，8 秒片段
    // 数秒即可生成；此时整片烧录还在后台继续
    connect(m_pipeline, &SubtitlePipeline::srtReady, this,
            [this](const QString &p, const QString &srt) { requestPreview(p, srt); });
    // 音频抽取写盘被拒（新构建程序首跑被安全机制按镜像路径拦截，进程树连坐、WMI
    // 亦被拒——2026-11-12 全通路实测）：无进程内自愈可能，管线已给出可行动指引
    //（重试一次 / 加信任区），此处不再做注定失败的重启
    connect(m_pipeline, &SubtitlePipeline::queueChanged, this,
            [this] { updateButtons(); });
    // 点任意行：该视频旁有同名成稿 srt 就展示预览（含失败/取消但曾有成稿的行）
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0)
            return;
        const QListWidgetItem *it = m_list->item(row);
        if (it)
            requestPreview(it->data(Qt::UserRole).toString());
    });
    updateButtons();
}

void DropWindow::requestPreview(const QString &videoPath)
{
    requestPreview(videoPath, srtSiblingPath(videoPath));
}

void DropWindow::requestPreview(const QString &videoPath, const QString &srtPath)
{
    if (!QFileInfo::exists(srtPath))
        return; // 无成稿（行未完成/曾被删）：保持当前预览不动
    m_previewVideo = videoPath;
    m_previewSrt = srtPath;
    m_preview->showFor(videoPath, srtPath, m_fontCombo->currentText(), m_sizeSpin->value());
}

void DropWindow::requestPreviewIfAny()
{
    // 换字体/字号时重生成当前预览目标（即改即见）；尚无目标则不动
    if (!m_previewVideo.isEmpty())
        requestPreview(m_previewVideo, m_previewSrt);
}

void DropWindow::enqueueFiles(const QStringList &paths)
{
    QStringList valid;
    for (const QString &raw : paths) {
        const QString path = QFileInfo(raw).absoluteFilePath();
        if (!QFileInfo::exists(path))
            continue;
        const int row = rowFor(path);
        if (row >= 0) {
            const QString state = m_list->item(row)->data(Qt::UserRole + 1).toString();
            if (state == QStringLiteral("排队中") || state == QStringLiteral("处理中"))
                continue; // 已在队列/正在处理：不重复加
            setRowState(row, QStringLiteral("排队中"), Theme::colorHint()); // 重新入队
        } else {
            auto *item = new QListWidgetItem(path + QStringLiteral("　—　排队中"), m_list);
            item->setData(Qt::UserRole, path);
            item->setData(Qt::UserRole + 1, QStringLiteral("排队中"));
            item->setForeground(Theme::colorHint());
        }
        valid << path;
    }
    if (!valid.isEmpty())
        m_pipeline->enqueue(valid);
    updateButtons();
}

int DropWindow::rowFor(const QString &path) const
{
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(Qt::UserRole).toString() == path)
            return i;
    }
    return -1;
}

void DropWindow::setRowState(int row, const QString &state, const QColor &color)
{
    QListWidgetItem *it = m_list->item(row);
    if (!it)
        return;
    const QString path = it->data(Qt::UserRole).toString();
    it->setText(path + QStringLiteral("　—　") + state);
    it->setData(Qt::UserRole + 1, state);
    it->setForeground(color);
}

void DropWindow::chooseFiles()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择视频"),
        QString(),
        QStringLiteral("视频文件 (*.mp4 *.mkv *.avi *.flv *.mov *.wmv *.ts *.webm *.m4v *.mpg);;"
                       "所有文件 (*)"));
    if (!files.isEmpty())
        enqueueFiles(files);
}

void DropWindow::clearPendingRows()
{
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem *it = m_list->item(i);
        const QString state = it->data(Qt::UserRole + 1).toString();
        if (state == QStringLiteral("排队中"))
            setRowState(i, QStringLiteral("已移除"), Theme::colorHint());
    }
    m_pipeline->clearQueue();
}

void DropWindow::openOutputFolder()
{
    if (m_lastSrtPath.isEmpty())
        return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(m_lastSrtPath).absolutePath()));
}

void DropWindow::updateButtons()
{
    m_cancelBtn->setEnabled(m_pipeline->isBusy());
    m_clearBtn->setEnabled(m_pipeline->pendingCount() > 0);
    m_folderBtn->setEnabled(!m_lastSrtPath.isEmpty());
}

void DropWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (!event->mimeData()->hasUrls())
        return;
    for (const QUrl &u : event->mimeData()->urls()) {
        if (u.isLocalFile() && looksLikeVideo(u.toLocalFile())) {
            event->acceptProposedAction();
            return;
        }
    }
}

void DropWindow::dropEvent(QDropEvent *event)
{
    QStringList files;
    for (const QUrl &u : event->mimeData()->urls())
        if (u.isLocalFile() && QFileInfo(u.toLocalFile()).isFile())
            files << u.toLocalFile();
    if (files.isEmpty())
        return;
    enqueueFiles(files);
    event->acceptProposedAction();
}
