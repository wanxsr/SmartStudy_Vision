#include "settingsdialog.h"

#include "fontlibrary.h"
#include "llmutils.h"
#include "remaster.h"
#include "uihelpers.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <random>

namespace {

// 模型下拉：首项「自动」(data 为空)，随后列出发现的模型文件(以文件名显示、data 为绝对路径)。
// 当前已配置的自定义路径不在发现列表里时也补进去，避免用户手动填过的路径丢失。
void populateModelCombo(QComboBox *combo, const QString &current, const QStringList &discovered,
                        const QString &autoLabel)
{
    combo->clear();
    combo->addItem(autoLabel, QString());
    for (const QString &path : discovered)
        combo->addItem(QFileInfo(path).fileName(), path);
    // Windows 路径大小写不敏感：注册表旧值与发现路径仅大小写不同时视为同一路径，
    // 否则会因 findData 精确匹配失手而追加一个同名的重复项
    const std::function<int()> indexOfCurrent = [&combo, &current]() -> int {
        for (int i = 0; i < combo->count(); ++i) {
            if (QString::compare(combo->itemData(i).toString(), current, Qt::CaseInsensitive) == 0)
                return i;
        }
        return -1;
    };
    if (!current.isEmpty() && indexOfCurrent() < 0)
        combo->addItem(QFileInfo(current).fileName(), current);
    const int sel = indexOfCurrent();
    combo->setCurrentIndex(sel >= 0 ? sel : 0);
}

// 长文本下拉不做宽度撑霸：sizeHint 只按 10 字估（横向滚动已禁用，撑爆页宽=内容被裁），
// 展开弹层时仍按最长项显示，不影响可读性
void makeComboShrinkable(QComboBox *combo)
{
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(10);
}

// 说明文字一律可换行：设置页只允许纵向滚动，不换行的长句会把整页最小宽度撑爆
QLabel *wrappedLabel(const QString &text, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    l->setWordWrap(true);
    return l;
}

// 画质预览的内置示例画面（未加载视频时用）：四个区块分别对应四段增强的效果
// 右上彩色渐变→色彩段；左下暗部→亮度段；中下噪声→降噪段；右下细线→锐化段
QImage makeEnhanceSampleFrame()
{
    QImage img(480, 300, QImage::Format_RGB888);
    for (int y = 0; y < 150; ++y)
        for (int x = 0; x < 480; ++x) {
            const int r = 80 + x * 100 / 480;
            const int g = 90 + y * 60 / 150;
            const int b = 110 + ((x / 40) % 2) * 60;
            img.setPixel(x, y, qRgb(r, g, b));
        }
    for (int y = 150; y < 300; ++y)
        for (int x = 0; x < 240; ++x)
            img.setPixel(x, y, qRgb(35 + (x % 60), 35 + (y % 50), 38));
    std::mt19937 rng(2026);
    std::uniform_int_distribution<int> noise(-28, 28);
    for (int y = 150; y < 300; ++y)
        for (int x = 240; x < 360; ++x) {
            const int v = qBound(0, 110 + noise(rng), 255);
            img.setPixel(x, y, qRgb(v, v, v));
        }
    for (int y = 150; y < 300; ++y)
        for (int x = 360; x < 480; ++x)
            img.setPixel(x, y, ((x + y) % 6 < 2) ? qRgb(80, 80, 80) : qRgb(170, 170, 170));
    return img;
}

} // namespace

namespace AppSettings {

QString ffmpegPath()
{
    QSettings s;
    return s.value(QStringLiteral("ffmpeg/path")).toString();
}

QColor subtitleTextColor()
{
    QSettings s;
    const QVariant v = s.value(QStringLiteral("subtitle/textColor"));
    return v.isValid() ? v.value<QColor>() : QColor(Qt::white);
}

int subtitleFontSize()
{
    QSettings s;
    return s.value(QStringLiteral("subtitle/fontSize"), 22).toInt();
}

QString subtitleFontFamily()
{
    QSettings s;
    QString v = s.value(QStringLiteral("subtitle/fontFamily")).toString().trimmed();
    // 旧白名单里的系统版权字体（微软雅黑等）烧录进导出视频分发有侵权风险 → 迁移到内置免费字体
    if (FontLibrary::isRiskyLegacy(v))
        v.clear();
    if (v.isEmpty())
        v = FontLibrary::defaultFamily();
    return v;
}

QColor subtitleKeywordColor()
{
    QSettings s;
    const QVariant v = s.value(QStringLiteral("subtitle/keywordColor"));
    return v.isValid() ? v.value<QColor>() : Theme::colorGold();
}

QColor clipMarkerColor()
{
    QSettings s;
    const QVariant v = s.value(QStringLiteral("clip/markerColor"));
    return v.isValid() ? v.value<QColor>() : Theme::colorGold();
}

QString asrEngine()
{
    QSettings s;
    // 旧键 subtitle/engine 的兼容读取已删：main.cpp 启动清理自 2026-09-14 就会删掉它，
    // 兼容分支永远读不到数据（审计 2026-10-13 定案：删兼容读，保留启动清理）
    const QString v = s.value(QStringLiteral("asr/engine")).toString().trimmed();
    return v.isEmpty() ? QStringLiteral("auto") : v;
}

QString senseVoiceModelPath()
{
    QSettings s;
    return s.value(QStringLiteral("asr/model")).toString().trimmed();
}

QString senseVoiceTokensPath()
{
    QSettings s;
    return s.value(QStringLiteral("asr/tokens")).toString().trimmed();
}

int asrSpeechGateDb()
{
    QSettings s;
    const int v = s.value(QStringLiteral("asr/speechGateDb"), -30).toInt();
    // 只允许三档，手改注册表出界时归位默认
    return v >= -20 ? -20 : v <= -40 ? -40 : -30;
}

QString asrLanguage()
{
    QSettings s;
    const QString lang =
        s.value(QStringLiteral("asr/language"), QStringLiteral("auto")).toString().trimmed();
    // auto=不指定语言，由 SenseVoice 按音频内容自动检测(其原生支持 zh/en/ja/ko/yue)；
    // 粤语(yue)选项已取消：旧配置存过 yue 的回落到自动检测
    static const QStringList kAllowed = {QStringLiteral("auto"), QStringLiteral("zh"),
                                         QStringLiteral("en"), QStringLiteral("ja"),
                                         QStringLiteral("ko")};
    return kAllowed.contains(lang, Qt::CaseInsensitive) ? lang.toLower()
                                                        : QStringLiteral("auto");
}

bool autoRecognizeSubtitles()
{
    QSettings s;
    return s.value(QStringLiteral("subtitle/autoRecognize"), true).toBool();
}

QString translateTargetLang()
{
    QSettings s;
    const QString lang =
        s.value(QStringLiteral("translate/targetLang"), QStringLiteral("zh")).toString().trimmed();
    static const QStringList kAllowed = {QStringLiteral("zh"), QStringLiteral("en"),
                                         QStringLiteral("ja"), QStringLiteral("ko")};
    return kAllowed.contains(lang, Qt::CaseInsensitive) ? lang.toLower()
                                                        : QStringLiteral("zh");
}

bool translateAutoAfterRecognize()
{
    QSettings s;
    return s.value(QStringLiteral("translate/autoAfterRecognize"), false).toBool();
}

int seekStepSeconds()
{
    QSettings s;
    return qBound(5, s.value(QStringLiteral("playback/seekStepSec"), 10).toInt(), 30);
}

QString llmApiBase()
{
    QSettings s;
    return s.value(QStringLiteral("llm/apiBase")).toString().trimmed();
}

QString llmApiKey()
{
    QSettings s;
    return s.value(QStringLiteral("llm/apiKey")).toString().trimmed();
}

QString llmApiModel()
{
    QSettings s;
    QString m = s.value(QStringLiteral("llm/apiModel")).toString().trimmed();
    // 旧默认模型迁移：GLM-4.7-Flash 是"混合思考"模型，逐行/结构化输出易被 reasoning
    // token 挤占且高峰 429 频繁，2026-10-19 起默认改回稳定的非推理快照
    // glm-4-flash-250414（此前自动迁移写入的 4.7-flash 一并迁回）。
    // 只迁移"旧默认值"，用户自填的其它模型名一律不动。
    if (m == QLatin1String("glm-4-flash") || m == QLatin1String("glm-4.7-flash")
        || m == QLatin1String("glm-4.5-flash") || m == QLatin1String("glm-4.5-flash-250414")) {
        m = QStringLiteral("glm-4-flash-250414");
        s.setValue(QStringLiteral("llm/apiModel"), m);
    }
    return m;
}

QString llmApiVisionModel()
{
    QSettings s;
    return s.value(QStringLiteral("llm/apiVisionModel")).toString().trimmed();
}

QString visionApiBase()
{
    QSettings s;
    return s.value(QStringLiteral("llm/visionApiBase")).toString().trimmed();
}

QString visionApiKey()
{
    QSettings s;
    return s.value(QStringLiteral("llm/visionApiKey")).toString().trimmed();
}

QString denoiseMode()
{
    QSettings s;
    // 默认 AI 增强（arnndn）：人声/网课主场景降噪质变（实测 14dB vs 标准档约 1dB），
    // 音乐类视频由用户手动切回标准档
    return s.value(QStringLiteral("denoise/mode"), QStringLiteral("ai")).toString().trimmed();
}

QString denoiseStrength()
{
    QSettings s;
    return s.value(QStringLiteral("denoise/strength"), QStringLiteral("medium"))
        .toString()
        .trimmed();
}

QString denoiseModelPath()
{
    QSettings s;
    return s.value(QStringLiteral("denoise/model")).toString().trimmed();
}

// ---- 知识卡片（cards/*，Obsidian 导出）----
QString obsidianVault()
{
    QSettings s;
    return s.value(QStringLiteral("cards/vault")).toString().trimmed();
}

bool autoExportCards()
{
    QSettings s;
    return s.value(QStringLiteral("cards/autoExport"), false).toBool();
}

bool cardsWithFrames()
{
    // 生成知识卡片时是否结合断点画面（截帧配图 + 画面文字识别），默认开
    QSettings s;
    return s.value(QStringLiteral("cards/withFrames"), true).toBool();
}

// ---- 画质增强四段（enhance/*，键缺失时给温和的默认值：全关、强度 50）----
namespace {

bool enhanceOn(const char *key)
{
    QSettings s;
    return s.value(QStringLiteral("enhance/%1").arg(key), false).toBool();
}

int enhanceStrength(const char *key)
{
    QSettings s;
    return qBound(0, s.value(QStringLiteral("enhance/%1").arg(key), 50).toInt(), 100);
}

} // namespace

bool enhanceVividOn() { return enhanceOn("vividOn"); }
int enhanceVividStrength() { return enhanceStrength("vividStrength"); }
bool enhanceDenoiseOn() { return enhanceOn("denoiseOn"); }
int enhanceDenoiseStrength() { return enhanceStrength("denoiseStrength"); }
bool enhanceToneOn() { return enhanceOn("toneOn"); }
int enhanceToneStrength() { return enhanceStrength("toneStrength"); }
bool enhanceSharpenOn() { return enhanceOn("sharpenOn"); }
int enhanceSharpenStrength() { return enhanceStrength("sharpenStrength"); }

QString enhanceMode()
{
    QSettings s;
    return s.value(QStringLiteral("enhance/mode"), QStringLiteral("agent")).toString()
                   == QStringLiteral("manual")
               ? QStringLiteral("manual")
               : QStringLiteral("agent");
}

// ---- AI 画质副本 / 真链导出（Remaster 管线；键同时参与副本缓存指纹）----
bool remasterTemporalOn() { QSettings s; return s.value(QStringLiteral("remaster/temporalOn"), true).toBool(); }
int remasterTemporalStrength() { QSettings s; return s.value(QStringLiteral("remaster/temporalStrength"), 35).toInt(); }
bool remasterDeband() { QSettings s; return s.value(QStringLiteral("remaster/deband"), false).toBool(); }
bool remasterDeblock() { QSettings s; return s.value(QStringLiteral("remaster/deblock"), false).toBool(); }
bool remasterSrOn() { QSettings s; return s.value(QStringLiteral("remaster/srOn"), false).toBool(); }
QString remasterSrModel() { QSettings s; return s.value(QStringLiteral("remaster/srModel"), QStringLiteral("realesr-animevideov3-x2")).toString(); }
int remasterSrTile() { QSettings s; return s.value(QStringLiteral("remaster/srTile"), 0).toInt(); }
bool remasterInterpOn() { QSettings s; return s.value(QStringLiteral("remaster/interpOn"), false).toBool(); }
double remasterInterpFps() { QSettings s; return s.value(QStringLiteral("remaster/interpFps"), 60.0).toDouble(); }
bool remasterNlmeansOn() { QSettings s; return s.value(QStringLiteral("remaster/nlmeansOn"), false).toBool(); }

} // namespace AppSettings

SettingsDialog::SettingsDialog(const QList<ShortcutRow> &shortcuts, QWidget *parent)
    : QDialog(parent)
    , m_shortcuts(shortcuts)
{
    setWindowTitle(QStringLiteral("设置"));
    // 弹窗保持紧凑：各页包滚动区后页内容不再撑大窗口（此前画质页加预览图后整窗被撑到很高）
    setMinimumSize(500, 380);
    resize(640, 540);

    m_tabs = new QTabWidget(this);
    auto addPage = [this](QWidget *page, const QString &title) {
        auto *sc = new QScrollArea(this);
        sc->setWidgetResizable(true);
        sc->setFrameShape(QFrame::NoFrame);
        // 只纵向滚动：页内容随视口宽度压缩（出现横向滚动条通常意味着某个控件
        // 把页的最小宽度撑爆，按控件逐个治理而不是加横条）
        sc->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        sc->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        sc->setWidget(page);
        m_tabs->addTab(sc, title);
    };
    addPage(makeGeneralPage(), QStringLiteral("通用/引擎"));
    addPage(makeSubtitlePage(), QStringLiteral("字体"));
    addPage(makeDenoisePage(), QStringLiteral("降噪"));
    addPage(makeEnhancePage(), QStringLiteral("画质"));
    addPage(makeApiPage(), QStringLiteral("在线 API"));
    addPage(makeShortcutsPage(), QStringLiteral("快捷键"));
    addPage(makeCardsPage(), QStringLiteral("知识卡片"));

    auto *buttonRow = new QHBoxLayout;
    auto *cancel = new QPushButton(QStringLiteral("取消"), this);
    auto *ok = new QPushButton(QStringLiteral("保存"), this);
    ok->setDefault(true);
    buttonRow->addStretch();
    buttonRow->addWidget(cancel);
    buttonRow->addWidget(ok);

    auto *lay = new QVBoxLayout(this);
    lay->addWidget(m_tabs, 1);

    // 画质 Agent 实时状态轮询（「画质」页展示，0.5s 刷新；provider 由主窗口注入）。
    // 页面不可见时直接跳过：否则停在字体页输 Key、调颜色时 GUI 线程仍以 2Hz 跑
    // OpenCV 全管线预览（修：任意页面都重处理的性能坑）
    m_agentPollTimer = new QTimer(this);
    connect(m_agentPollTimer, &QTimer::timeout, this, [this]() {
        if (!m_previewAfter || !m_previewAfter->isVisible())
            return; // 非「画质」页（QTabStack 隐藏页 isVisible=false）
        if (m_agentStatusProvider)
            m_agentStatusLabel->setText(m_agentStatusProvider());
        // 滑杆跟随 AI：智能模式下回写 Agent 实际参数（用户改过滑杆则停止跟随）
        if (m_agentOptionsProvider && m_followAgent
            && (!m_enhanceMode || m_enhanceMode->currentIndex() == 0))
            pushAgentOptionsToStages(m_agentOptionsProvider());
        updateEnhancePreview(); // 智能模式下 Agent 参数随播放变化，预览同步刷新
    });
    m_agentPollTimer->start(500);
    lay->addLayout(buttonRow);

    connect(ok, &QPushButton::clicked, this, [this]() {
        save();
        accept();
    });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
}

void SettingsDialog::selectTab(int index)
{
    if (m_tabs && index >= 0 && index < m_tabs->count())
        m_tabs->setCurrentIndex(index);
}

// 画质预览图宽度可缩（150~240），标签尺寸变化时按新尺寸重采样，避免拉伸模糊
bool SettingsDialog::eventFilter(QObject *obj, QEvent *ev)
{
    if ((obj == m_previewBefore || obj == m_previewAfter) && ev->type() == QEvent::Resize)
        updateEnhancePreview();
    return QDialog::eventFilter(obj, ev);
}

QWidget *SettingsDialog::makeGeneralPage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setContentsMargins(16, 16, 16, 16);

    // ---- 自动识别字幕：导入/打开视频时是否自动生成（关掉可避免自动与队列重复识别）----
    m_autoRecogSubs = AppSettings::autoRecognizeSubtitles();
    {
        auto *cb = new QCheckBox(QStringLiteral("导入/打开视频后自动识别字幕"), w);
        cb->setChecked(m_autoRecogSubs);
        form->addRow(QStringLiteral(""), cb);
        connect(cb, &QCheckBox::toggled, this, [this](bool on) { m_autoRecogSubs = on; });
    }

    // ---- 快进/快退步长：播放时 ←/→ 每次跳转的秒数（普通窗口与全屏一致） ----
    m_seekStep = AppSettings::seekStepSeconds();
    {
        auto *step = new QSpinBox(w);
        step->setRange(5, 30);
        step->setSingleStep(1);
        step->setSuffix(QStringLiteral(" 秒"));
        step->setValue(m_seekStep);
        step->setToolTip(QStringLiteral("播放时按 ← / → 快退/快进的秒数（最小 5，最大 30）"));
        form->addRow(QStringLiteral("快进/快退步长（← / →）"), step);
        connect(step, QOverload<int>::of(&QSpinBox::valueChanged), this,
                [this](int v) { m_seekStep = v; });
    }

    auto addBrowseRow = [this, form](QLineEdit *edit, const QString &label,
                                     const QString &filter, QWidget *parent) {
        auto *row = new QHBoxLayout;
        row->addWidget(edit, 1);
        auto *btn = new QPushButton(QStringLiteral("浏览…"), parent);
        row->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this, edit, filter]() {
            const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("选择文件"),
                                                           QString(), filter);
            if (!f.isEmpty())
                edit->setText(f);
        });
        form->addRow(label, row);
    };

    // ---- ffmpeg ----
    m_ffmpeg = new QLineEdit(AppSettings::ffmpegPath(), w);
    m_ffmpeg->setPlaceholderText(QStringLiteral("留空则自动搜索 PATH / 常见安装位置"));
#ifdef Q_OS_WIN
    const QString ffmpegFilter = QStringLiteral("可执行文件 (ffmpeg*.exe);;所有文件 (*)");
#else
    const QString ffmpegFilter = QStringLiteral("可执行文件 (ffmpeg*);;所有文件 (*)");
#endif
    addBrowseRow(m_ffmpeg, QStringLiteral("ffmpeg 路径"), ffmpegFilter, w);
    form->addRow(QStringLiteral(""),
                 wrappedLabel(QStringLiteral("用于字幕时长探测与视频导出。"), w));

    // ---- 语音识别引擎：SenseVoice（本地）为主，模拟引擎供流程体验 ----
    m_engineCombo = new QComboBox(w);
    m_engineCombo->addItem(QStringLiteral("自动（SenseVoice 优先）"));
    m_engineCombo->addItem(QStringLiteral("SenseVoice（本地，中文推荐）"));
    m_engineCombo->addItem(QStringLiteral("模拟引擎（不读音频，供流程体验）"));
    makeComboShrinkable(m_engineCombo);
    const QString engine = AppSettings::asrEngine();
    m_engineCombo->setCurrentIndex(engine == QStringLiteral("sensevoice") ? 1
                                    : engine == QStringLiteral("mock")     ? 2
                                                                          : 0);
    form->addRow(QStringLiteral("语音识别引擎"), m_engineCombo);

    m_svModel = new QComboBox(w);
    makeComboShrinkable(m_svModel);
    populateModelCombo(m_svModel, AppSettings::senseVoiceModelPath(),
                       LlmUtils::availableOnnxModels(),
                       QStringLiteral("自动（默认 model.int8.onnx）"));
    form->addRow(QStringLiteral("SenseVoice 模型"), m_svModel);

    m_svTokens = new QLineEdit(AppSettings::senseVoiceTokensPath(), w);
    m_svTokens->setPlaceholderText(
        QStringLiteral("tokens.txt；留空自动在程序目录 tools/sherpa 查找"));
    addBrowseRow(m_svTokens, QStringLiteral("SenseVoice 词表"),
                 QStringLiteral("文本文件 (*.txt);;所有文件 (*)"), w);

    // ---- 人声判定灵敏度：低音量视频整片出不了字幕时改"高"再试（详见帮助） ----
    m_speechGate = new QComboBox(w);
    m_speechGate->addItem(QStringLiteral("高（保留弱音量人声，-40dB）"));
    m_speechGate->addItem(QStringLiteral("标准（-30dB）"));
    m_speechGate->addItem(QStringLiteral("强过滤（更狠剔除配乐，-20dB）"));
    makeComboShrinkable(m_speechGate);
    const int gateDb = AppSettings::asrSpeechGateDb();
    m_speechGate->setCurrentIndex(gateDb <= -40 ? 0 : gateDb >= -20 ? 2 : 1);
    form->addRow(QStringLiteral("人声判定灵敏度"), m_speechGate);
    form->addRow(
        QStringLiteral(""),
        wrappedLabel(QStringLiteral("识别前先按此门限区分人声与静音/配乐：门限过高会把小音量的"
                                  "人声也当静音剔除（整片无字幕），过低则配乐幻觉字幕变多。"),
                   w));

    // ---- 识别语言：auto=由 SenseVoice 自动检测（模型原生支持 zh/en/ja/ko/yue）；
    //      指定单一语言在混说场景更稳，自动检测适合语种不确定的视频 ----
    m_asrLang = new QComboBox(w);
    m_asrLang->addItem(QStringLiteral("自动检测"), QStringLiteral("auto"));
    m_asrLang->addItem(QStringLiteral("中文"), QStringLiteral("zh"));
    m_asrLang->addItem(QStringLiteral("英语"), QStringLiteral("en"));
    m_asrLang->addItem(QStringLiteral("日语"), QStringLiteral("ja"));
    m_asrLang->addItem(QStringLiteral("韩语"), QStringLiteral("ko"));
    const int langIdx = m_asrLang->findData(AppSettings::asrLanguage());
    m_asrLang->setCurrentIndex(langIdx < 0 ? 0 : langIdx);
    form->addRow(QStringLiteral("识别语言"), m_asrLang);

    // ---- 字幕翻译（2026-11-13 自子项目移植）：目标语言 + 自动翻译开关 ----
    m_translateLang = new QComboBox(w);
    m_translateLang->addItem(QStringLiteral("简体中文"), QStringLiteral("zh"));
    m_translateLang->addItem(QStringLiteral("English"), QStringLiteral("en"));
    m_translateLang->addItem(QStringLiteral("日本語"), QStringLiteral("ja"));
    m_translateLang->addItem(QStringLiteral("한국어"), QStringLiteral("ko"));
    const int trIdx = m_translateLang->findData(AppSettings::translateTargetLang());
    m_translateLang->setCurrentIndex(trIdx < 0 ? 0 : trIdx);
    form->addRow(QStringLiteral("字幕翻译目标语言"), m_translateLang);
    m_autoTranslateChk = new QCheckBox(QStringLiteral("识别完成后自动翻译（双语字幕）"), w);
    m_autoTranslateChk->setChecked(AppSettings::translateAutoAfterRecognize());
    m_autoTranslateChk->setToolTip(QStringLiteral(
        "开启后：字幕识别（含 AI 校对）完成即自动入队「翻译字幕」任务；默认关，"
        "手动入口在字幕面板「翻译字幕」按钮 / 工具菜单 / 课程列表右键。仅走云端（需 API Key）"));
    form->addRow(QStringLiteral(""), m_autoTranslateChk);

    // ---- 说明（识别本地离线；校对/总结等文本后处理统一走「在线 API」云端） ----
    auto *tip = new QLabel(
        QStringLiteral("SenseVoice：中文最准最快（约 17 倍实时）；模型可在下拉里选，"
                       "新下载的模型放到 tools/sherpa 后会自动出现在列表里。\n"
                       "字幕校对（手动触发）：仅走「在线 API」页的云端大模型（需填 Key，"
                       "免费）。识别完成后不会自动执行，点「工具 → AI 优化字幕」、"
                       "字幕面板「AI 校对字幕」或课程列表右键即可校对。\n"
                       "内容总结 / AI 自动标签同样走「在线 API」页的云端免费大模型。\n"
                       "语音识别全流程本地离线，不依赖任何云端服务。"),
        w);
    tip->setWordWrap(true);
    form->addRow(QStringLiteral(""), tip);
    return w;
}

QWidget *SettingsDialog::makeSubtitlePage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setContentsMargins(16, 16, 16, 16);

    // 字体（字族）：只保留**免费可商用**字体——系统预装的微软雅黑/宋体/黑体等为
    // 方正/微软版权字体，烧录进导出视频分发有侵权风险，已整体移除。
    // 内置 Noto Sans CJK SC（思源黑体同源，OFL 授权）随程序分发，开箱即用；
    // 本机另装有思源/霞鹜/阿里普惠等免费字体时也会自动列出。
    m_fontFamily = AppSettings::subtitleFontFamily();
    {
        auto *fc = new QComboBox(w);
        QStringList whitelist = FontLibrary::safeFamilies();
        if (whitelist.isEmpty())
            whitelist << QStringLiteral("系统默认"); // 无内置字体时的兜底显示
        fc->addItems(whitelist);
        if (!m_fontFamily.isEmpty()) {
            if (whitelist.contains(m_fontFamily)) {
                fc->setCurrentText(m_fontFamily);
            } else {
                // 兼容显示：当前值不在安全名单时临时加进列表，选中其他项后即切换
                fc->insertItem(0, m_fontFamily);
            }
        }
        form->addRow(QStringLiteral("字体"), fc);
        connect(fc, &QComboBox::currentTextChanged, this,
                [this](const QString &t) {
                    m_fontFamily = t == QStringLiteral("系统默认") ? QString() : t;
                    updateFontPreview();
                });
    }

    // 字号
    m_fontSize = AppSettings::subtitleFontSize();
    {
        auto *size = new QSpinBox(w);
        size->setRange(12, 72);
        size->setSingleStep(2);
        size->setSuffix(QStringLiteral(" px"));
        size->setValue(m_fontSize);
        form->addRow(QStringLiteral("字号"), size);
        connect(size, QOverload<int>::of(&QSpinBox::valueChanged), this,
                [this](int v) { m_fontSize = v; updateFontPreview(); });
    }

    // 一个颜色选择行辅助：label 绑定到成员 QColor；onChange 供预览刷新
    auto addColorRow = [this, form, w](const QString &label, QColor &ref,
                                       const QString &title,
                                       std::function<void()> onChange = {}) {
        auto *row = new QHBoxLayout;
        auto *swatch = new QLabel(QStringLiteral("■"), w);
        swatch->setFixedSize(40, 22);
        auto *btn = new QPushButton(QStringLiteral("选择颜色…"), w);
        row->addWidget(swatch);
        row->addWidget(btn);
        row->addStretch();
        form->addRow(label, row);
        auto updateSwatch = [swatch, &ref]() {
            swatch->setStyleSheet(QStringLiteral("color:%1;background:%1;border-radius:3px;")
                                      .arg(ref.name()));
        };
        updateSwatch();
        connect(btn, &QPushButton::clicked, this, [this, &ref, updateSwatch, title, onChange]() {
            const QColor c = QColorDialog::getColor(ref, this, title);
            if (c.isValid()) {
                ref = c;
                updateSwatch();
                if (onChange)
                    onChange();
            }
        });
    };

    m_textColor = AppSettings::subtitleTextColor();
    m_outline = AppSettings::subtitleOutline();
    m_bgOpacity = AppSettings::subtitleBgOpacity();
    m_margin = AppSettings::subtitleBottomMargin();
    m_weight = AppSettings::subtitleWeight();

    // 实时预览：按当前字体/字号/颜色/字重/描边/底条即时渲染（深底模拟播放画面）
    m_fontPreview = new QLabel(w);
    m_fontPreview->setMinimumHeight(56);
    m_fontPreview->setAlignment(Qt::AlignCenter);
    m_fontPreview->setWordWrap(true);
    m_fontPreview->setStyleSheet(
        QStringLiteral("background:#202020;border-radius:4px;padding:8px;"));
    form->addRow(QStringLiteral("预览"), m_fontPreview);
    auto refreshPreview = [this]() { updateFontPreview(); };

    addColorRow(QStringLiteral("字幕颜色"), m_textColor, QStringLiteral("选择字幕颜色"),
                refreshPreview);
    m_keywordColor = AppSettings::subtitleKeywordColor();
    addColorRow(QStringLiteral("关键词颜色"), m_keywordColor, QStringLiteral("选择关键词高亮颜色"),
                refreshPreview);
    m_markerColor = AppSettings::clipMarkerColor();
    addColorRow(QStringLiteral("手动断点颜色"), m_markerColor,
                QStringLiteral("手动断点的标记颜色（断点管理面板与进度条标记一致；关键词/场景/AI 断点为固定类型色）"));

    // 描边 / 底条 / 边距 / 字重
    m_outlineChk = new QCheckBox(QStringLiteral("描边（浅色背景下提升可读性）"), w);
    m_outlineChk->setChecked(m_outline);
    connect(m_outlineChk, &QCheckBox::toggled, this, [this](bool on) {
        m_outline = on;
        updateFontPreview();
    });

    m_bgOpacitySpin = new QSpinBox(w);
    m_bgOpacitySpin->setRange(0, 80);
    m_bgOpacitySpin->setSuffix(QStringLiteral(" %"));
    m_bgOpacitySpin->setValue(m_bgOpacity);
    connect(m_bgOpacitySpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int v) {
                m_bgOpacity = v;
                updateFontPreview();
            });

    m_marginSpin = new QSpinBox(w);
    m_marginSpin->setRange(0, 200);
    m_marginSpin->setSuffix(QStringLiteral(" px"));
    m_marginSpin->setValue(m_margin);
    connect(m_marginSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int v) {
                m_margin = v;
                updateFontPreview();
            });

    m_weightCombo = new QComboBox(w);
    // 中文字体没有独立的 600 字重（600/700 渲染相同），只提供常规/加粗两档
    m_weightCombo->addItems({QStringLiteral("常规"),
                             QStringLiteral("加粗（默认）")});
    m_weightCombo->setCurrentIndex(m_weight >= 600 ? 1 : 0);
    connect(m_weightCombo, &QComboBox::currentIndexChanged, this, [this](int idx) {
        m_weight = idx == 1 ? 700 : 400;
        updateFontPreview();
    });

    form->addRow(QStringLiteral(""), m_outlineChk);
    form->addRow(QStringLiteral("底条不透明度"), m_bgOpacitySpin);
    form->addRow(QStringLiteral("字幕底部边距"), m_marginSpin);
    form->addRow(QStringLiteral("字重"), m_weightCombo);

    form->addRow(QStringLiteral(""),
                 wrappedLabel(QStringLiteral("字幕底条默认全透明；描边/底条用于浅色画面下的可读性；"
                                           "底部边距是额外留白（0=贴底）。\n"
                                           "字体列表仅含免费可商用字体（内置思源黑体系 + 本机已装的"
                                           "免费字体），导出烧录字幕同样使用所选字体，无版权风险；"
                                           "微软雅黑/宋体等系统字体因商用授权限制已移除。"),
                            w));
    updateFontPreview();
    return w;
}

// 字体页实时预览：与播放器同一套样式规则（深底模拟播放画面）
void SettingsDialog::updateFontPreview()
{
    if (!m_fontPreview)
        return;
    QString css = QStringLiteral("color:%1;font-size:%2px;font-weight:%3;background:#202020;")
                      .arg(m_textColor.name())
                      .arg(m_fontSize)
                      .arg(m_weight);
    if (!m_fontFamily.isEmpty())
        css += QStringLiteral("font-family:'%1';").arg(m_fontFamily);
    if (m_bgOpacity > 0)
        css += QStringLiteral("background:rgba(0,0,0,%1%);padding:4px 12px;border-radius:4px;")
                   .arg(m_bgOpacity);
    if (m_outline)
        css += QStringLiteral("text-shadow:0 0 3px #000,0 0 3px #000,"
                              "1px 1px 2px #000,-1px 1px 2px #000,"
                              "1px -1px 2px #000,-1px -1px 2px #000;");
    // 关键词着色示例：只有被标注的关键词本身用关键词色，其余文字保持字幕色（与播放器一致）
    m_fontPreview->setStyleSheet(css);
    m_fontPreview->setTextFormat(Qt::RichText);
    m_fontPreview->setText(QStringLiteral("字幕预览示例：今天讲<span style=\"color:%1;\">二叉树</span>的遍历 123")
                               .arg(m_keywordColor.name()));
}

// 音频降噪（独立成页）：算法/强度全局档位，播放副本与导出共用同一份滤镜链。
QWidget *SettingsDialog::makeDenoisePage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setContentsMargins(16, 16, 16, 16);

    m_denoiseMode = new QComboBox(w);
    m_denoiseMode->addItem(QStringLiteral("标准（afftdn，稳态噪声/音乐类适用，零模型）"));
    m_denoiseMode->addItem(QStringLiteral("AI 增强（arnndn，语音网课，键盘声等非稳态噪声）"));
    makeComboShrinkable(m_denoiseMode);
    m_denoiseMode->setCurrentIndex(AppSettings::denoiseMode() == QStringLiteral("ai") ? 1 : 0);
    form->addRow(QStringLiteral("降噪算法"), m_denoiseMode);

    m_denoiseStrength = new QComboBox(w);
    m_denoiseStrength->addItems({QStringLiteral("轻（保留更多原声细节）"),
                                 QStringLiteral("中（默认）"),
                                 QStringLiteral("强（安静环境听感更净）")});
    makeComboShrinkable(m_denoiseStrength);
    const QString st = AppSettings::denoiseStrength();
    m_denoiseStrength->setCurrentIndex(st == QStringLiteral("light")   ? 0
                                       : st == QStringLiteral("strong") ? 2
                                                                        : 1);
    form->addRow(QStringLiteral("降噪强度"), m_denoiseStrength);

    m_denoiseModel = new QLineEdit(AppSettings::denoiseModelPath(), w);
    m_denoiseModel->setPlaceholderText(
        QStringLiteral("rnnoise 模型 *.rnnn；留空自动在 tools/rnnoise 查找（AI 档用）"));
    {
        auto *row = new QHBoxLayout;
        row->addWidget(m_denoiseModel, 1);
        auto *btn = new QPushButton(QStringLiteral("浏览…"), w);
        row->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this]() {
            const QString f = QFileDialog::getOpenFileName(
                this, QStringLiteral("选择文件"), QString(),
                QStringLiteral("rnnoise 模型 (*.rnnn);;所有文件 (*)"));
            if (!f.isEmpty())
                m_denoiseModel->setText(f);
        });
        form->addRow(QStringLiteral("降噪模型"), row);
    }

    auto *tip = new QLabel(
        QStringLiteral("降噪作用于播放副本与导出，画面始终原样。改动算法/强度/模型后，"
                       "开启降噪播放的视频会自动删除旧副本并按新配置重建。"
                       "AI 档是语音专用模型，音乐会被误压——音乐类视频请用标准档。"),
        w);
    tip->setWordWrap(true);
    form->addRow(QStringLiteral(""), tip);
    return w;
}

// 画质增强：顶部选增强模式（智能 Agent / 手动），下面四段 = 开关 + 强度 0~100。
// 智能模式下四段滑杆是「手动干预」：改动并保存的段被钉住（Agent 不再调它），
// 「恢复全自动」清除全部干预；手动模式下四段直通滤镜链（原行为）。
// 工具栏「画质增强」是总开关；保存后经主窗口推给滤镜线程/Agent。
QWidget *SettingsDialog::makeEnhancePage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setContentsMargins(16, 16, 16, 16);

    m_enhanceMode = new QComboBox(w);
    m_enhanceMode->addItem(QStringLiteral("智能 Agent（自动感知画面并调参；滑杆为手动干预）"));
    m_enhanceMode->addItem(QStringLiteral("手动（四段滑杆直接控制）"));
    makeComboShrinkable(m_enhanceMode);
    m_enhanceMode->setCurrentIndex(AppSettings::enhanceMode() == QStringLiteral("manual") ? 1 : 0);
    form->addRow(QStringLiteral("增强模式"), m_enhanceMode);

    // 画质 Agent 实时状态：怎么优化、当前调了多少参数、为什么变化（0.5s 轮询刷新）
    auto *agentBox = new QGroupBox(QStringLiteral("画质 Agent 实时状态（每 0.5 秒刷新）"), w);
    auto *agLay = new QVBoxLayout(agentBox);
    m_agentStatusLabel = new QLabel(agentBox);
    m_agentStatusLabel->setWordWrap(true);
    m_agentStatusLabel->setTextFormat(Qt::PlainText);
    m_agentStatusLabel->setText(m_agentStatusProvider ? m_agentStatusProvider()
                                                      : QStringLiteral("（运行中可实时查看）"));
    agLay->addWidget(m_agentStatusLabel);
    form->addRow(QStringLiteral(""), agentBox);

    auto makeStage = [this, form, w](int idx, const QString &label, const QString &tip, bool on,
                                     int strength, QCheckBox **chk, QSpinBox **spin) {
        *chk = new QCheckBox(QStringLiteral("开启"), w);
        (*chk)->setChecked(on);
        *spin = new QSpinBox(w);
        (*spin)->setRange(0, 100);
        (*spin)->setValue(strength);
        // 全局 QSS 的 padding:4px 10px 会吞掉固定宽度的文本区（"100" 显示不全），覆盖之
        (*spin)->setFixedWidth(64);
        (*spin)->setStyleSheet(QStringLiteral("QSpinBox{padding:1px 2px;}"));
        (*spin)->setToolTip(
            QStringLiteral("%1\n智能模式下拖动滑杆=在 AI 参数基础上微调（AI 冻结；"
                           "画面大变后重新检测并保留您的微调）")
                .arg(tip));
        // 真滑杆：与数字框双向同步（拖杆/输数字均可）
        auto *slider = new QSlider(Qt::Horizontal, w);
        slider->setRange(0, 100);
        slider->setValue(strength);
        slider->setToolTip((*spin)->toolTip());
        auto *row = new QHBoxLayout;
        row->addWidget(*chk);
        row->addWidget(slider, 1);
        row->addWidget(*spin);
        form->addRow(label, row);
        // 记录打开时的有效值（关=0），保存时对比判断用户是否改过该段
        // 任一控件变化 → 停止跟随 Agent（AI 不再回写）；预览由 0.5s 轮询统一刷新——
        // 拖动滑杆时 valueChanged 以鼠标回报率连发，逐事件全管线重处理会卡输入
        auto userEdited = [this, idx]() {
            if (!m_updatingFromAgent) {
                m_followAgent = false;
                m_stageTouched[idx] = true;
                updateFollowHint();
            }
        };
        connect(*chk, &QCheckBox::toggled, this, [userEdited](bool) { userEdited(); });
        QSpinBox *spinPtr = *spin;
        connect(*spin, &QSpinBox::valueChanged, this, [this, slider, spinPtr, userEdited](int v) {
            QSignalBlocker b(slider);
            slider->setValue(v);
            spinPtr->setValue(v);
            userEdited();
        });
        connect(slider, &QSlider::valueChanged, this,
                [this, spinPtr, userEdited](int v) {
            QSignalBlocker b(spinPtr);
            spinPtr->setValue(v);
            userEdited();
        });   // Agent 回写滑杆时同步滑杆位置：pushAgentOptionsToStages 里统一处理（见下）
        m_stageSliders[idx] = slider;
    };

    makeStage(0, QStringLiteral("色彩"), QStringLiteral("对比度与饱和度微调"),
              AppSettings::enhanceVividOn(), AppSettings::enhanceVividStrength(),
              &m_enVividChk, &m_enVividSpin);
    makeStage(1, QStringLiteral("降噪"), QStringLiteral("引导滤波（半分辨率处理保实时），去 sensor/压缩噪声"),
              AppSettings::enhanceDenoiseOn(), AppSettings::enhanceDenoiseStrength(),
              &m_enDenoiseChk, &m_enDenoiseSpin);
    makeStage(2, QStringLiteral("亮度"), QStringLiteral("CLAHE 局部对比度 + Gamma 提亮暗部"),
              AppSettings::enhanceToneOn(), AppSettings::enhanceToneStrength(),
              &m_enToneChk, &m_enToneSpin);
    makeStage(3, QStringLiteral("锐化"), QStringLiteral("unsharp mask 轻度锐化，增强文字/边缘"),
              AppSettings::enhanceSharpenOn(), AppSettings::enhanceSharpenStrength(),
              &m_enSharpenChk, &m_enSharpenSpin);

    // 增强效果预览：左"增强前"右"增强后"。手动模式跟随本页滑杆即时刷新；
    // 智能模式显示 Agent 实际参数的处理结果；未加载视频用内置示例画面。
    auto *previewBox = new QGroupBox(QStringLiteral("增强效果预览"), w);
    auto *pvLay = new QVBoxLayout(previewBox);
    m_followHint = new QLabel(previewBox);
    m_followHint->setWordWrap(true);
    pvLay->addWidget(m_followHint);
    updateFollowHint();
    auto *imgRow = new QHBoxLayout;
    imgRow->addStretch();
    for (bool isBefore : { true, false }) {
        auto *col = new QVBoxLayout;
        QLabel *lbl = new QLabel(previewBox);
        // 宽度可缩（150~240）：两张图固定 480px 会把页最小宽度撑爆（横向滚动已禁用）
        lbl->setFixedHeight(150);
        lbl->setMinimumWidth(150);
        lbl->setMaximumWidth(240);
        lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setStyleSheet(QStringLiteral("background:#111;border:1px solid #333;"));
        lbl->installEventFilter(this); // 尺寸变化时重采样预览图（见 eventFilter）
        QLabel *cap = new QLabel(previewBox);
        cap->setAlignment(Qt::AlignCenter);
        if (isBefore) {
            m_previewBefore = lbl;
            m_previewLeftCap = cap;
            cap->setText(QStringLiteral("增强前"));
        } else {
            m_previewAfter = lbl;
            m_previewRightCap = cap;
            cap->setText(QStringLiteral("增强后"));
        }
        col->addWidget(lbl);
        col->addWidget(cap);
        imgRow->addLayout(col);
    }
    imgRow->addStretch();
    pvLay->addLayout(imgRow);
    m_previewCaption = new QLabel(previewBox);
    m_previewCaption->setWordWrap(true);
    pvLay->addWidget(m_previewCaption);
    form->addRow(QStringLiteral(""), previewBox);
    // 模式切换影响预览的参数来源（智能=Agent 实际参数 / 手动=滑杆）
    connect(m_enhanceMode, &QComboBox::currentIndexChanged, this,
            [this](int) { updateEnhancePreview(); });

    // 清除全部手动干预（Agent 恢复全自动）
    auto *autoBtn = new QPushButton(QStringLiteral("恢复全自动（清除微调偏移）"), w);
    connect(autoBtn, &QPushButton::clicked, this, [this](bool) {
        // 重新交给 AI：滑杆恢复跟随 Agent
        m_followAgent = true;
        m_autoRestore = true;
        for (bool &t : m_stageTouched)
            t = false;
        updateFollowHint();
    });
    form->addRow(QStringLiteral("手动干预"), autoBtn);

    // ---- AI 画质副本 / 真链导出（Remaster 管线：导出勾「画质增强」与「生成AI画质副本」共用）----
    auto *rmBox = new QGroupBox(QStringLiteral("AI 画质副本 / 真链导出（离线重制管线）"), w);
    auto *rmGrid = new QGridLayout(rmBox);
    int rmRow = 0;
    m_rmTemporalChk = new QCheckBox(QStringLiteral("时域降噪（静止画面多帧平均去噪斑，运动区自动跟随）"), rmBox);
    m_rmTemporalChk->setChecked(AppSettings::remasterTemporalOn());
    m_rmTemporalChk->setToolTip(QStringLiteral("离线专属：播放端为保实时只做空域降噪；"
                                               "副本/导出按帧序列平均，干净度更高且不拖影"));
    rmGrid->addWidget(m_rmTemporalChk, rmRow++, 0, 1, 3);
    rmGrid->addWidget(new QLabel(QStringLiteral("时域降噪强度"), rmBox), rmRow, 0);
    m_rmTemporalSpin = new QSpinBox(rmBox);
    m_rmTemporalSpin->setRange(0, 100);
    m_rmTemporalSpin->setValue(AppSettings::remasterTemporalStrength());
    m_rmTemporalSpin->setFixedWidth(64);
    m_rmTemporalSpin->setStyleSheet(QStringLiteral("QSpinBox{padding:1px 2px;}"));
    rmGrid->addWidget(m_rmTemporalSpin, rmRow, 1);
    ++rmRow;
    m_rmDebandChk = new QCheckBox(QStringLiteral("去色带（天空/渐变区的色阶断裂，HEVC 低码率源常见）"), rmBox);
    m_rmDebandChk->setChecked(AppSettings::remasterDeband());
    rmGrid->addWidget(m_rmDebandChk, rmRow++, 0, 1, 3);
    m_rmDeblockChk = new QCheckBox(QStringLiteral("去块（低码率压缩块缘，画质差的老录屏适用）"), rmBox);
    m_rmDeblockChk->setChecked(AppSettings::remasterDeblock());
    rmGrid->addWidget(m_rmDeblockChk, rmRow++, 0, 1, 3);
    m_rmNlmeansChk = new QCheckBox(QStringLiteral("GPU 精降噪（Vulkan 非局部均值——传统降噪质量标杆；较慢）"), rmBox);
    m_rmNlmeansChk->setChecked(AppSettings::remasterNlmeansOn());
    m_rmNlmeansChk->setToolTip(QStringLiteral("非局部均值是传统降噪的质量标杆，噪点重的老片收益大；处理较慢"));
    if (!Remaster::vulkanDenoiseAvailable()) {
        m_rmNlmeansChk->setEnabled(false);
        m_rmNlmeansChk->setToolTip(QStringLiteral("本机 Vulkan 不可用（显卡驱动或 ffmpeg 不支持），此功能禁用"));
    }
    rmGrid->addWidget(m_rmNlmeansChk, rmRow++, 0, 1, 3);
    m_rmSrChk = new QCheckBox(QStringLiteral("AI 超分（Real-ESRGAN，画面放大重细节）"), rmBox);
    m_rmSrChk->setChecked(AppSettings::remasterSrOn());
    rmGrid->addWidget(m_rmSrChk, rmRow, 0, 1, 3);
    ++rmRow;
    rmGrid->addWidget(new QLabel(QStringLiteral("超分模型"), rmBox), rmRow, 0);
    m_rmSrModel = new QComboBox(rmBox);
    m_rmSrModel->addItem(QStringLiteral("realesr-animevideov3-x2（视频模型·快·2倍）"),
                         QStringLiteral("realesr-animevideov3-x2"));
    m_rmSrModel->addItem(QStringLiteral("realesr-animevideov3-x3（视频模型·快·3倍）"),
                         QStringLiteral("realesr-animevideov3-x3"));
    m_rmSrModel->addItem(QStringLiteral("realesr-animevideov3-x4（视频模型·快·4倍）"),
                         QStringLiteral("realesr-animevideov3-x4"));
    m_rmSrModel->addItem(QStringLiteral("realesrgan-x4plus（通用照片模型·慢·4倍）"),
                         QStringLiteral("realesrgan-x4plus"));
    if (!Remaster::locateRealesrgan().isEmpty()
        && QFileInfo::exists(QFileInfo(Remaster::locateRealesrgan()).absolutePath()
                             + QStringLiteral("/models/RealESRGAN_General_x4_v3.param")))
        m_rmSrModel->addItem(QStringLiteral("realesr-general-x4v3（真人/通用·4倍·推荐真人课程）"),
                             QStringLiteral("RealESRGAN_General_x4_v3"));
    m_rmSrModel->setCurrentIndex(qMax(0, m_rmSrModel->findData(AppSettings::remasterSrModel())));
    rmGrid->addWidget(m_rmSrModel, rmRow, 1, 1, 2);
    ++rmRow;
    rmGrid->addWidget(new QLabel(QStringLiteral("超分显存分块"), rmBox), rmRow, 0);
    m_rmSrTile = new QComboBox(rmBox);
    m_rmSrTile->addItem(QStringLiteral("自动"), 0);
    m_rmSrTile->addItem(QStringLiteral("256（显存紧张/游戏同开）"), 256);
    m_rmSrTile->addItem(QStringLiteral("384"), 384);
    m_rmSrTile->addItem(QStringLiteral("512"), 512);
    m_rmSrTile->setCurrentIndex(qMax(0, m_rmSrTile->findData(AppSettings::remasterSrTile())));
    rmGrid->addWidget(m_rmSrTile, rmRow, 1, 1, 2);
    ++rmRow;
    m_rmInterpChk = new QCheckBox(QStringLiteral("AI 插帧（RIFE 补帧，低帧率录屏顺滑化）"), rmBox);
    m_rmInterpChk->setChecked(AppSettings::remasterInterpOn());
    rmGrid->addWidget(m_rmInterpChk, rmRow, 0, 1, 3);
    ++rmRow;
    rmGrid->addWidget(new QLabel(QStringLiteral("目标帧率"), rmBox), rmRow, 0);
    m_rmInterpFps = new QComboBox(rmBox);
    m_rmInterpFps->addItem(QStringLiteral("48"), 48.0);
    m_rmInterpFps->addItem(QStringLiteral("60"), 60.0);
    m_rmInterpFps->addItem(QStringLiteral("120"), 120.0);
    const double wantFps = AppSettings::remasterInterpFps();
    int fpsIdx = m_rmInterpFps->findData(wantFps);
    if (fpsIdx < 0)
        fpsIdx = 1;
    m_rmInterpFps->setCurrentIndex(fpsIdx);
    rmGrid->addWidget(m_rmInterpFps, rmRow, 1, 1, 2);
    ++rmRow;
    if (Remaster::locateRealesrgan().isEmpty() || Remaster::locateRife().isEmpty()) {
        auto *miss = new QLabel(
            QStringLiteral("提示：%1%2 未找到，对应 AI 段不可用（可从 GitHub 下载 ncnn-vulkan "
                           "预编译包放到 tools/ 下）")
                .arg(Remaster::locateRealesrgan().isEmpty()
                         ? QStringLiteral("tools/realesrgan")
                         : QString(),
                     Remaster::locateRife().isEmpty() ? QStringLiteral("、tools/rife") : QString()),
            rmBox);
        miss->setWordWrap(true);
        miss->setStyleSheet(QStringLiteral("color:#FFB020;"));
        rmGrid->addWidget(miss, rmRow++, 0, 1, 3);
    }
    form->addRow(QStringLiteral(""), rmBox);

    // 底部原有一大段灰色说明文字：小字号+灰字在深色底上难辨认（用户反馈），已清空；
    // 关键信息保留在各控件的 tooltip 与帮助文档里。
    updateEnhancePreview(); // 打开即出预览（provider 注入在构造之后，首次用示例画面）
    return w;
}

// 本页四段滑杆的当前值组装成增强参数（手动模式预览用；未点保存也生效）
VideoFx::Options SettingsDialog::currentEnhanceOptions() const
{
    VideoFx::Options o;
    o.vivid = { m_enVividChk && m_enVividChk->isChecked(),
                m_enVividSpin ? m_enVividSpin->value() : 50 };
    o.denoise = { m_enDenoiseChk && m_enDenoiseChk->isChecked(),
                  m_enDenoiseSpin ? m_enDenoiseSpin->value() : 50 };
    o.tone = { m_enToneChk && m_enToneChk->isChecked(),
               m_enToneSpin ? m_enToneSpin->value() : 50 };
    o.sharpen = { m_enSharpenChk && m_enSharpenChk->isChecked(),
                  m_enSharpenSpin ? m_enSharpenSpin->value() : 50 };
    return o;
}

// 刷新预览。三种形态：
//   跟随 AI（智能模式未动滑杆）：  左=增强前原图      右=Agent 实际输出
//   微调中（用户动过滑杆）：      左=AI 草稿          右=您的细调——差异即用户修改
//   手动模式：                    左=增强前原图      右=本页滑杆输出
void SettingsDialog::updateEnhancePreview()
{
    if (!m_previewBefore || !m_previewAfter)
        return;
    QImage src = m_previewSourceProvider ? m_previewSourceProvider() : QImage();
    const bool fromVideo = !src.isNull();
    if (src.isNull())
        src = makeEnhanceSampleFrame();
    if (qMax(src.width(), src.height()) > 480)
        src = src.scaled(480, 480, Qt::KeepAspectRatio, Qt::FastTransformation);

    const bool agentMode = m_enhanceMode && m_enhanceMode->currentIndex() == 0;
    const bool refining = agentMode && !m_followAgent; // 用户正在微调

    const VideoFx::Options agentOpts =
        (agentMode && m_agentOptionsProvider) ? m_agentOptionsProvider() : currentEnhanceOptions();
    const QImage draft = VideoFx::apply(src, agentOpts); // AI 草稿（Agent 输出）

    // 目标尺寸 = 标签当前大小（宽度可缩，随窗口 150~240 浮动）；尚未布局时按最大尺寸出图
    QSize pvSize = m_previewBefore->size();
    if (pvSize.width() < m_previewBefore->minimumWidth())
        pvSize = QSize(240, 150);

    m_previewBefore->setPixmap(QPixmap::fromImage(src).scaled(
        pvSize, Qt::KeepAspectRatio, Qt::SmoothTransformation));

    if (refining) {
        // 左 = AI 草稿；右 = 用户细调（滑杆值）——对比差异即用户的修改
        const QImage tuned = VideoFx::apply(src, currentEnhanceOptions());
        m_previewAfter->setPixmap(QPixmap::fromImage(tuned).scaled(
            pvSize, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        m_previewLeftCap->setText(QStringLiteral("AI 草稿"));
        m_previewRightCap->setText(QStringLiteral("您的细调"));
        m_previewCaption->setText(
            QStringLiteral("对比 = AI 草稿 vs 您的细调（拖动滑杆实时更新）；"
                           "保存后 AI 冻结并应用细调值，画面大变时重新检测并保留您的修改"));
    } else {
        m_previewAfter->setPixmap(QPixmap::fromImage(draft).scaled(
            pvSize, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        m_previewLeftCap->setText(QStringLiteral("增强前"));
        m_previewRightCap->setText(agentMode ? QStringLiteral("AI 增强输出") : QStringLiteral("增强后"));
        m_previewCaption->setText(
            fromVideo ? QStringLiteral("来源：当前播放画面（拖动上方滑杆即可进入微调对比）")
                      : QStringLiteral("来源：内置示例画面（未加载视频）"));
    }
}

// 跟随状态提示：AI 调参 → 用户微调（AI 冻结）→ 画面大变 AI 重检测（保留微调偏移）
void SettingsDialog::updateFollowHint()
{
    if (!m_followHint)
        return;
    m_followHint->setText(m_followAgent
                              ? QStringLiteral("滑杆跟随 AI：智能模式下随 Agent 参数实时变化；"
                                              "您拖动滑杆即进入微调（AI 冻结当前参数）")
                              : QStringLiteral("微调模式：以您的修改为准，AI 暂停调参；"
                                               "画面大变后 AI 重新检测（保留您的微调偏移），"
                                               "「恢复全自动」可清除微调"));
}

// Agent 参数 → 回写四段滑杆/开关（仅跟随模式下调用；回写期抑制"用户改动"判定）
void SettingsDialog::pushAgentOptionsToStages(const VideoFx::Options &opt)
{
    if (!m_followAgent || m_updatingFromAgent || !m_enVividChk)
        return;
    m_updatingFromAgent = true;
    auto apply = [this](QCheckBox *chk, QSpinBox *spin, QSlider *slider, bool on, int v) {
        chk->setChecked(on);
        spin->setValue(v);
        if (slider) {
            QSignalBlocker b(slider);
            slider->setValue(v);
        }
    };
    apply(m_enVividChk, m_enVividSpin,
          m_stageSliders[0], opt.vivid.on, opt.vivid.strength);
    apply(m_enDenoiseChk, m_enDenoiseSpin,
          m_stageSliders[1], opt.denoise.on, opt.denoise.strength);
    apply(m_enToneChk, m_enToneSpin,
          m_stageSliders[2], opt.tone.on, opt.tone.strength);
    apply(m_enSharpenChk, m_enSharpenSpin,
          m_stageSliders[3], opt.sharpen.on, opt.sharpen.strength);
    m_updatingFromAgent = false;
}

// 在线大模型 API（内容总结专用页，与本地引擎分开）：
// 默认免费大模型 = 智谱 GLM（bigmodel.cn 注册即得免费 Key）。
// 任何 OpenAI 兼容服务均可（DeepSeek/Kimi/SiliconFlow…），请求失败直接报错；
// 服务商预设一键填地址与模型名，接高端模型后把档位切「收费」放宽并发与分块预算。
QWidget *SettingsDialog::makeApiPage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setLabelAlignment(Qt::AlignRight);

    auto *head = wrappedLabel(
        QStringLiteral("内容总结 / AI 问答 / 断点识别等云端调用走 OpenAI 兼容 API（默认免费智谱 GLM）。"
                       "可接入 DeepSeek 等高端模型：预设一键填地址与模型名，粘贴对应 Key，"
                       "档位选「收费」即可（云端并发 2→6、分块预算同步放宽）。"), w);
    form->addRow(QStringLiteral(""), head);

    // 服务商预设：只改写下方地址/模型名输入框（保存才生效；Key 自己粘贴）。
    // 默认停在「不更改」，避免每次打开设置都重置用户已配置的值
    m_apiPreset = new QComboBox(w);
    m_apiPreset->addItem(QStringLiteral("智谱 GLM（免费，open.bigmodel.cn 注册）"));
    m_apiPreset->addItem(QStringLiteral("DeepSeek"));
    m_apiPreset->addItem(QStringLiteral("硅基流动 SiliconFlow"));
    m_apiPreset->addItem(QStringLiteral("不更改 / 自定义"));
    m_apiPreset->setCurrentIndex(3);
    form->addRow(QStringLiteral("服务商预设"), m_apiPreset);

    // 模型档位：决定云端并发闸（免费 2 / 收费 6）与校对/翻译的分块预算。此前该开关
    // 只在字幕工具子项目里，主程序补上同一开关（读写同一键 llm/apiTier）
    m_apiTier = new QComboBox(w);
    m_apiTier->addItem(QStringLiteral("免费档（并发 2，智谱免费 Key 适用）"));
    m_apiTier->addItem(QStringLiteral("收费档（并发 6，DeepSeek 等付费模型选这个）"));
    m_apiTier->setCurrentIndex(LlmUtils::cloudTierPaid() ? 1 : 0);
    form->addRow(QStringLiteral("模型档位"), m_apiTier);

    m_apiBase = new QLineEdit(AppSettings::llmApiBase(), w);
    m_apiBase->setPlaceholderText(
        QStringLiteral("默认智谱 https://open.bigmodel.cn/api/paas/v4；可填任意 OpenAI 兼容地址"));
    form->addRow(QStringLiteral("API 地址"), m_apiBase);

    m_apiKey = new QLineEdit(AppSettings::llmApiKey(), w);
    m_apiKey->setEchoMode(QLineEdit::Password);
    m_apiKey->setPlaceholderText(
        QStringLiteral("粘贴 API Key（智谱注册即得免费 Key）；未配置时生成总结会提示"));
    form->addRow(QStringLiteral("API Key"), m_apiKey);

    m_apiModel = new QLineEdit(AppSettings::llmApiModel(), w);
    m_apiModel->setPlaceholderText(
        QStringLiteral("默认 glm-4-flash-250414（免费）；可换 deepseek-chat 等任意模型名"));
    form->addRow(QStringLiteral("模型名"), m_apiModel);

    // ---- 视觉 API（扫描页 OCR / 断点画面识别）：留空跟随主 API ----
    // 主 API 换成 DeepSeek 等纯文本服务时，视觉调用可单独留在智谱（DeepSeek 官方
    // 接口暂无视觉模型），文本与视觉两路互不干扰
    form->addRow(QStringLiteral(""),
                 wrappedLabel(QStringLiteral("视觉 API（扫描页 OCR / 断点画面识别；留空=跟随上方主 API）"), w));
    m_visionApiBase = new QLineEdit(AppSettings::visionApiBase(), w);
    m_visionApiBase->setPlaceholderText(
        QStringLiteral("留空=跟随上方 API 地址；可单独填视觉服务商地址"));
    form->addRow(QStringLiteral("视觉 API 地址"), m_visionApiBase);

    m_visionApiKey = new QLineEdit(AppSettings::visionApiKey(), w);
    m_visionApiKey->setEchoMode(QLineEdit::Password);
    m_visionApiKey->setPlaceholderText(QStringLiteral("留空=跟随上方 API Key"));
    form->addRow(QStringLiteral("视觉 API Key"), m_visionApiKey);

    m_apiVisionModel = new QLineEdit(AppSettings::llmApiVisionModel(), w);
    m_apiVisionModel->setPlaceholderText(
        QStringLiteral("默认 glm-4v-flash（智谱免费视觉）；可换任意多模态模型名"));
    form->addRow(QStringLiteral("视觉模型名"), m_apiVisionModel);

    // 预设联动：改写地址/模型名输入框（不动 Key）
    connect(m_apiPreset, &QComboBox::currentIndexChanged, this, [this](int idx) {
        switch (idx) {
        case 0: // 智谱：清空即回内置默认（地址/模型空值 = 智谱 glm-4-flash-250414）
            m_apiBase->clear();
            m_apiModel->clear();
            break;
        case 1: // DeepSeek：官方 OpenAI 兼容端点；模型名可再手改 deepseek-reasoner 等
            m_apiBase->setText(QStringLiteral("https://api.deepseek.com"));
            m_apiModel->setText(QStringLiteral("deepseek-chat"));
            break;
        case 2: // 硅基流动：聚合平台，模型名按其控制台所订模型填写
            m_apiBase->setText(QStringLiteral("https://api.siliconflow.cn/v1"));
            m_apiModel->clear();
            break;
        default:
            break; // 不更改：保持当前输入
        }
    });

    auto *tip = new QLabel(
        QStringLiteral("预设只改写地址/模型名输入框，保存后生效；Key 请到对应服务商官网注册获取。\n"
                       "视觉 API 与主 API 可指向不同服务商：主 API 用 DeepSeek 等纯文本高端模型时，"
                       "扫描页/画面识别仍可留在智谱视觉模型。\n"
                       "未配置 Key 时点生成会明确提示；请求失败也会直接报错（检查网络/Key）。"),
        w);
    tip->setWordWrap(true);
    form->addRow(QStringLiteral(""), tip);
    return w;
}

// 知识卡片（内容 Agent）：Obsidian Vault 目录 + 自动导出开关。
// Vault 目录是本程序第一个"选目录"的设置项（此前只有选文件）。
QWidget *SettingsDialog::makeCardsPage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setLabelAlignment(Qt::AlignRight);

    auto *head = wrappedLabel(
        QStringLiteral("知识卡片可导出为 Markdown 笔记（双向链接+标签），Obsidian、Logseq、思源笔记、"
                       "Typora 等笔记软件均可打开，复习时看文档即可。"), w);
    form->addRow(QStringLiteral(""), head);

    // Vault 目录行：输入框 + 浏览（选目录）
    m_vaultEdit = new QLineEdit(AppSettings::obsidianVault(), w);
    m_vaultEdit->setPlaceholderText(QStringLiteral("选择笔记库根目录（如 Obsidian Vault；导出到其下「知映」子文件夹）"));
    auto *vaultRow = new QHBoxLayout;
    vaultRow->addWidget(m_vaultEdit, 1);
    auto *browse = new QPushButton(QStringLiteral("浏览…"), w);
    vaultRow->addWidget(browse);
    auto *vaultHost = new QWidget(w);
    vaultHost->setLayout(vaultRow);
    form->addRow(QStringLiteral("笔记库目录"), vaultHost);
    connect(browse, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择 Markdown 笔记库目录"),
            m_vaultEdit->text().trimmed().isEmpty()
                ? QString()
                : m_vaultEdit->text().trimmed());
        if (!dir.isEmpty())
            m_vaultEdit->setText(QDir::toNativeSeparators(dir));
    });

    m_autoExportCards = AppSettings::autoExportCards();
    auto *autoChk = new QCheckBox(QStringLiteral("生成知识卡片后自动导出到笔记库"), w);
    autoChk->setChecked(m_autoExportCards);
    form->addRow(QStringLiteral(""), autoChk);
    connect(autoChk, &QCheckBox::toggled, this,
            [this](bool on) { m_autoExportCards = on; });

    // 结合断点画面（自卡片面板移入设置）：对手动/AI 断点截帧作卡片配图，
    // 云端识别画面文字（PPT/板书）一并总结；无断点时自动只按字幕生成
    m_cardsFramesChk = new QCheckBox(QStringLiteral("结合断点画面（断点截帧作配图+画面文字识别）"), w);
    m_cardsFramesChk->setChecked(AppSettings::cardsWithFrames());
    m_cardsFramesChk->setToolTip(QStringLiteral(
        "对手动断点与 AI 断点截帧：缩略图作卡片配图，云端识别画面文字（PPT/板书）一并总结。"
        "无断点时自动只按字幕生成"));
    form->addRow(QStringLiteral(""), m_cardsFramesChk);

    auto *tip = wrappedLabel(
        QStringLiteral("导出为纯本地操作（断网可用）：会在笔记库下创建「知映」文件夹，按课程\n"
                       "分子目录存放卡片笔记与课程总览；只写新增/变化的卡片，已删除的卡片\n"
                       "对应文件一并清理；Obsidian 用户的 .obsidian 配置目录与其他文件绝不触碰。\n"
                       "卡片里的时间戳链接（zhiying://）点击可唤起本程序并跳到对应画面。"),
        w);
    tip->setWordWrap(true);
    form->addRow(QStringLiteral(""), tip);
    return w;
}

QWidget *SettingsDialog::makeShortcutsPage()
{
    auto *w = new QWidget(this);
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(8, 8, 8, 8);

    auto *table = new QTableWidget(int(m_shortcuts.size()), 3, w);
    UiHelpers::setupTable(table, {QStringLiteral("动作"), QStringLiteral("快捷键"),
                                  QStringLiteral("说明")});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    // 列宽 Stretch 已保证恒等于视口宽；横条策略再关一层，确保绝不出现横向滚动条
    table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    for (int i = 0; i < m_shortcuts.size(); ++i) {
        const ShortcutRow &r = m_shortcuts.at(i);
        table->setItem(i, 0, new QTableWidgetItem(r.action));
        table->setItem(i, 1, new QTableWidgetItem(r.key));
        table->setItem(i, 2, new QTableWidgetItem(r.description));
    }
    lay->addWidget(table, 1);
    lay->addWidget(wrappedLabel(QStringLiteral("快捷键当前不可在界面自定义，便于稳定记忆。"), w));
    return w;
}

void SettingsDialog::save()
{
    QSettings s;
    s.setValue(QStringLiteral("subtitle/autoRecognize"), m_autoRecogSubs);
    s.setValue(QStringLiteral("playback/seekStepSec"), m_seekStep);
    s.setValue(QStringLiteral("ffmpeg/path"), m_ffmpeg->text().trimmed());
    const int ei = m_engineCombo->currentIndex();
    s.setValue(QStringLiteral("asr/engine"),
               ei == 1 ? QStringLiteral("sensevoice")
                       : ei == 2 ? QStringLiteral("mock")
                                 : QStringLiteral("auto"));
    s.setValue(QStringLiteral("asr/model"),
               m_svModel ? m_svModel->currentData().toString() : QString());
    s.setValue(QStringLiteral("asr/tokens"), m_svTokens->text().trimmed());
    if (m_speechGate) {
        const int gi = m_speechGate->currentIndex();
        s.setValue(QStringLiteral("asr/speechGateDb"),
                   gi == 0 ? -40 : gi == 2 ? -20 : -30);
    }
    s.setValue(QStringLiteral("asr/language"),
               m_asrLang ? m_asrLang->currentData().toString() : QStringLiteral("auto"));
    s.setValue(QStringLiteral("llm/apiBase"), m_apiBase ? m_apiBase->text().trimmed() : QString());
    // 字幕翻译（双语）：目标语言 + 自动翻译开关
    if (m_translateLang)
        s.setValue(QStringLiteral("translate/targetLang"),
                   m_translateLang->currentData().toString());
    if (m_autoTranslateChk)
        s.setValue(QStringLiteral("translate/autoAfterRecognize"), m_autoTranslateChk->isChecked());
    s.setValue(QStringLiteral("llm/apiKey"), m_apiKey ? m_apiKey->text().trimmed() : QString());
    s.setValue(QStringLiteral("llm/apiModel"),
               m_apiModel ? m_apiModel->text().trimmed() : QString());
    s.setValue(QStringLiteral("llm/apiVisionModel"),
               m_apiVisionModel ? m_apiVisionModel->text().trimmed() : QString());
    s.setValue(QStringLiteral("llm/visionApiBase"),
               m_visionApiBase ? m_visionApiBase->text().trimmed() : QString());
    s.setValue(QStringLiteral("llm/visionApiKey"),
               m_visionApiKey ? m_visionApiKey->text().trimmed() : QString());
    // 模型档位（free/paid）：云端并发闸（LlmUtils::cloudMaxInFlight）与校对/翻译
    // 分层并发按此取值；换 DeepSeek 等收费模型后应选「收费」
    s.setValue(QStringLiteral("llm/apiTier"),
               m_apiTier && m_apiTier->currentIndex() == 1 ? QStringLiteral("paid")
                                                           : QStringLiteral("free"));
    // 降噪三要素先算出再写：与保存前对比得 denoiseChanged（副本缓存键含该指纹，
    // 变了主窗口要对当前播放视频删旧副本、按新配置重建）
    const QString dnMode = m_denoiseMode && m_denoiseMode->currentIndex() == 1
                               ? QStringLiteral("ai")
                               : QStringLiteral("standard");
    const QString dnStrength = !m_denoiseStrength ? QStringLiteral("medium")
                               : m_denoiseStrength->currentIndex() == 0 ? QStringLiteral("light")
                               : m_denoiseStrength->currentIndex() == 2 ? QStringLiteral("strong")
                                                                        : QStringLiteral("medium");
    const QString dnModel = m_denoiseModel ? m_denoiseModel->text().trimmed() : QString();
    const bool denoiseChanged = dnMode != AppSettings::denoiseMode()
                                || dnStrength != AppSettings::denoiseStrength()
                                || dnModel != AppSettings::denoiseModelPath();
    s.setValue(QStringLiteral("denoise/mode"), dnMode);
    s.setValue(QStringLiteral("denoise/strength"), dnStrength);
    s.setValue(QStringLiteral("denoise/model"), dnModel);
    // 画质增强四段（开关+强度）
    s.setValue(QStringLiteral("enhance/vividOn"),
               m_enVividChk && m_enVividChk->isChecked());
    s.setValue(QStringLiteral("enhance/vividStrength"),
               m_enVividSpin ? m_enVividSpin->value() : 50);
    s.setValue(QStringLiteral("enhance/denoiseOn"),
               m_enDenoiseChk && m_enDenoiseChk->isChecked());
    s.setValue(QStringLiteral("enhance/denoiseStrength"),
               m_enDenoiseSpin ? m_enDenoiseSpin->value() : 50);
    s.setValue(QStringLiteral("enhance/toneOn"),
               m_enToneChk && m_enToneChk->isChecked());
    s.setValue(QStringLiteral("enhance/toneStrength"),
               m_enToneSpin ? m_enToneSpin->value() : 50);
    s.setValue(QStringLiteral("enhance/sharpenOn"),
               m_enSharpenChk && m_enSharpenChk->isChecked());
    s.setValue(QStringLiteral("enhance/sharpenStrength"),
               m_enSharpenSpin ? m_enSharpenSpin->value() : 50);
    // AI 画质副本 / 真链导出（这些键参与副本缓存指纹：改动后旧副本自动失效、需重新生成）
    s.setValue(QStringLiteral("remaster/temporalOn"),
               m_rmTemporalChk && m_rmTemporalChk->isChecked());
    s.setValue(QStringLiteral("remaster/temporalStrength"),
               m_rmTemporalSpin ? m_rmTemporalSpin->value() : 35);
    s.setValue(QStringLiteral("remaster/deband"),
               m_rmDebandChk && m_rmDebandChk->isChecked());
    s.setValue(QStringLiteral("remaster/deblock"),
               m_rmDeblockChk && m_rmDeblockChk->isChecked());
    s.setValue(QStringLiteral("remaster/nlmeansOn"),
               m_rmNlmeansChk && m_rmNlmeansChk->isChecked());
    s.setValue(QStringLiteral("remaster/srOn"), m_rmSrChk && m_rmSrChk->isChecked());
    s.setValue(QStringLiteral("remaster/srModel"),
               m_rmSrModel ? m_rmSrModel->currentData().toString()
                           : QStringLiteral("realesr-animevideov3-x2"));
    s.setValue(QStringLiteral("remaster/srTile"),
               m_rmSrTile ? m_rmSrTile->currentData().toInt() : 0);
    s.setValue(QStringLiteral("remaster/interpOn"),
               m_rmInterpChk && m_rmInterpChk->isChecked());
    s.setValue(QStringLiteral("remaster/interpFps"),
               m_rmInterpFps ? m_rmInterpFps->currentData().toDouble() : 60.0);
    // 增强模式 + 手动干预：智能模式下滑杆为「微调」语义——跟随回写的值不算用户修改；
    // 只有用户真正动过滑杆（m_followAgent=false）时，保存才把差异交给主窗口换算成偏移
    // 下发（设置页不直接持有 Agent，偏移计算在 MainWindow::applyEnhanceSettings 做）
    const bool agentMode = !m_enhanceMode || m_enhanceMode->currentIndex() == 0;
    s.setValue(QStringLiteral("enhance/mode"), agentMode ? QStringLiteral("agent")
                                                         : QStringLiteral("manual"));
    s.setValue(QStringLiteral("subtitle/outline"), m_outline);
    s.setValue(QStringLiteral("subtitle/bgOpacity"), m_bgOpacity);
    s.setValue(QStringLiteral("subtitle/bottomMargin"), m_margin);
    s.setValue(QStringLiteral("subtitle/weight"), m_weight);
    s.setValue(QStringLiteral("subtitle/fontFamily"), m_fontFamily);
    s.setValue(QStringLiteral("subtitle/textColor"), m_textColor);
    s.setValue(QStringLiteral("subtitle/fontSize"), m_fontSize);
    s.setValue(QStringLiteral("subtitle/keywordColor"), m_keywordColor);
    s.setValue(QStringLiteral("clip/markerColor"), m_markerColor);
    // 知识卡片（Obsidian 导出）
    s.setValue(QStringLiteral("cards/vault"), m_vaultEdit ? m_vaultEdit->text().trimmed() : QString());
    s.setValue(QStringLiteral("cards/autoExport"), m_autoExportCards);
    s.setValue(QStringLiteral("cards/withFrames"),
               m_cardsFramesChk ? m_cardsFramesChk->isChecked() : true);
    emit settingsApplied();
    if (denoiseChanged)
        emit denoiseSettingsChanged();
}

// ---- 字幕样式扩展（播放器、导出共用） ----
namespace AppSettings {
namespace {
int clampRange(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}
} // namespace

bool subtitleOutline()
{
    QSettings s;
    return s.value(QStringLiteral("subtitle/outline"), false).toBool();
}

int subtitleBgOpacity()
{
    QSettings s;
    return clampRange(s.value(QStringLiteral("subtitle/bgOpacity"), 0).toInt(), 0, 80);
}

int subtitleBottomMargin()
{
    QSettings s;
    return clampRange(s.value(QStringLiteral("subtitle/bottomMargin"), 0).toInt(), 0, 200);
}

int subtitleWeight()
{
    QSettings s;
    // 中文字体没有独立的 600 字重，600 与 700 渲染相同 → 旧默认值 600 归一为加粗（保持原观感）
    int v = s.value(QStringLiteral("subtitle/weight"), 600).toInt();
    if (v >= 600)
        v = 700;
    return clampRange(v, 400, 700);
}

} // namespace AppSettings
