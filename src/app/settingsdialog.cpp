#include "settingsdialog.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTabWidget>
#include <QVBoxLayout>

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
    return s.value(QStringLiteral("subtitle/fontFamily")).toString();
}

QColor subtitleKeywordColor()
{
    QSettings s;
    const QVariant v = s.value(QStringLiteral("subtitle/keywordColor"));
    return v.isValid() ? v.value<QColor>() : QColor(QStringLiteral("#FFD700"));
}

QColor clipMarkerColor()
{
    QSettings s;
    const QVariant v = s.value(QStringLiteral("clip/markerColor"));
    return v.isValid() ? v.value<QColor>() : QColor(QStringLiteral("#FFD700"));
}

double silenceNoiseDb()
{
    QSettings s;
    return s.value(QStringLiteral("silence/noiseDb"), -35.0).toDouble();
}

double silenceMinSeconds()
{
    QSettings s;
    return s.value(QStringLiteral("silence/minSeconds"), 0.6).toDouble();
}

QString asrEngine()
{
    QSettings s;
    QString v = s.value(QStringLiteral("asr/engine")).toString().trimmed();
    if (v.isEmpty()) {
        // 兼容旧配置 subtitle/engine：显式 mock 仍走模拟，其余视作 auto
        const QString legacy =
            s.value(QStringLiteral("subtitle/engine")).toString().trimmed();
        v = (legacy == QStringLiteral("mock")) ? QStringLiteral("mock")
                                               : QStringLiteral("auto");
    }
    return v;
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

QString whisperCliPath()
{
    QSettings s;
    return s.value(QStringLiteral("whisper/cli")).toString();
}

QString whisperModelPath()
{
    QSettings s;
    return s.value(QStringLiteral("whisper/model")).toString();
}

bool autoRecognizeSubtitles()
{
    QSettings s;
    return s.value(QStringLiteral("subtitle/autoRecognize"), true).toBool();
}

int seekStepSeconds()
{
    QSettings s;
    return qBound(5, s.value(QStringLiteral("playback/seekStepSec"), 10).toInt(), 30);
}

QString llamaCliPath()
{
    QSettings s;
    return s.value(QStringLiteral("llm/cli")).toString().trimmed();
}

QString polishModelPath()
{
    QSettings s;
    return s.value(QStringLiteral("llm/polishModel")).toString().trimmed();
}

QString summaryModelPath()
{
    QSettings s;
    return s.value(QStringLiteral("llm/summaryModel")).toString().trimmed();
}

bool autoPolishSubtitles()
{
    QSettings s;
    return s.value(QStringLiteral("llm/autoPolish"), true).toBool();
}

QString llmProvider()
{
    // 默认在线 API（免费大模型 GLM-4-Flash）；未配 Key 时总结自动回退本地模型
    QSettings s;
    return s.value(QStringLiteral("llm/provider"), QStringLiteral("openai")).toString().trimmed();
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
    return s.value(QStringLiteral("llm/apiModel")).toString().trimmed();
}

QString denoiseMode()
{
    QSettings s;
    return s.value(QStringLiteral("denoise/mode"), QStringLiteral("standard")).toString().trimmed();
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

} // namespace AppSettings

SettingsDialog::SettingsDialog(const QList<ShortcutRow> &shortcuts, QWidget *parent)
    : QDialog(parent)
    , m_shortcuts(shortcuts)
{
    setWindowTitle(QStringLiteral("设置"));
    setMinimumSize(560, 380);

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(makeGeneralPage(), QStringLiteral("通用/引擎"));
    m_tabs->addTab(makeSubtitlePage(), QStringLiteral("字体"));
    m_tabs->addTab(makeSilencePage(), QStringLiteral("静音检测"));
    m_tabs->addTab(makeApiPage(), QStringLiteral("在线 API"));
    m_tabs->addTab(makeShortcutsPage(), QStringLiteral("快捷键"));

    auto *buttonRow = new QHBoxLayout;
    auto *cancel = new QPushButton(QStringLiteral("取消"), this);
    auto *ok = new QPushButton(QStringLiteral("保存"), this);
    ok->setDefault(true);
    buttonRow->addStretch();
    buttonRow->addWidget(cancel);
    buttonRow->addWidget(ok);

    auto *lay = new QVBoxLayout(this);
    lay->addWidget(m_tabs, 1);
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
    addBrowseRow(m_ffmpeg, QStringLiteral("ffmpeg 路径"),
                 QStringLiteral("可执行文件 (ffmpeg*.exe);;所有文件 (*)"), w);
    form->addRow(QStringLiteral(""),
                 new QLabel(QStringLiteral("用于静音分析、字幕时长探测、Whisper 取音频与视频导出。"), w));

    // ---- 语音识别引擎：四选一，模型路径全部可自由指定（不写死，便于后续换语言模型） ----
    m_engineCombo = new QComboBox(w);
    m_engineCombo->addItem(QStringLiteral("自动（SenseVoice 优先，缺失回退 Whisper）"));
    m_engineCombo->addItem(QStringLiteral("SenseVoice（本地，中文推荐）"));
    m_engineCombo->addItem(QStringLiteral("Whisper（whisper.cpp，多语言）"));
    m_engineCombo->addItem(QStringLiteral("模拟引擎（不读音频，供流程体验）"));
    const QString engine = AppSettings::asrEngine();
    m_engineCombo->setCurrentIndex(engine == QStringLiteral("sensevoice") ? 1
                                    : engine == QStringLiteral("whisper") ? 2
                                    : engine == QStringLiteral("mock")     ? 3
                                                                          : 0);
    form->addRow(QStringLiteral("语音识别引擎"), m_engineCombo);

    m_svModel = new QLineEdit(AppSettings::senseVoiceModelPath(), w);
    m_svModel->setPlaceholderText(
        QStringLiteral("model.int8.onnx；留空自动在程序目录 tools/sherpa 查找"));
    addBrowseRow(m_svModel, QStringLiteral("SenseVoice 模型"),
                 QStringLiteral("ONNX 模型 (*.onnx);;所有文件 (*)"), w);

    m_svTokens = new QLineEdit(AppSettings::senseVoiceTokensPath(), w);
    m_svTokens->setPlaceholderText(
        QStringLiteral("tokens.txt；留空自动在程序目录 tools/sherpa 查找"));
    addBrowseRow(m_svTokens, QStringLiteral("SenseVoice 词表"),
                 QStringLiteral("文本文件 (*.txt);;所有文件 (*)"), w);

    m_whisperCli = new QLineEdit(AppSettings::whisperCliPath(), w);
    m_whisperCli->setPlaceholderText(QStringLiteral("whisper-cli.exe 路径；留空自动在 PATH 找"));
    addBrowseRow(m_whisperCli, QStringLiteral("whisper-cli"),
                 QStringLiteral("whisper-cli (whisper-cli.exe);;所有文件 (*)"), w);

    m_whisperModel = new QLineEdit(AppSettings::whisperModelPath(), w);
    m_whisperModel->setPlaceholderText(
        QStringLiteral("ggml-*.bin 模型文件（中文/多语言/英文可自由更换）"));
    addBrowseRow(m_whisperModel, QStringLiteral("Whisper 模型"),
                 QStringLiteral("ggml 模型 (*.bin);;所有文件 (*)"), w);

    // ---- 本地大模型引擎：字幕校对(1.5B) + 内容总结兜底，均走 llama-cli（llama.cpp/GGUF）----
    // （内容总结的在线 API 配置在单独的「在线 API」页）
    form->addRow(QStringLiteral(""),
                 new QLabel(QStringLiteral("本地大模型引擎（字幕校对 / 内容总结兜底）"), w));
    m_llamaCli = new QLineEdit(AppSettings::llamaCliPath(), w);
    m_llamaCli->setPlaceholderText(
        QStringLiteral("llama-cli.exe；留空自动在程序目录 tools/llama 查找"));
    addBrowseRow(m_llamaCli, QStringLiteral("llama-cli"),
                 QStringLiteral("llama-cli (llama-cli.exe);;所有文件 (*)"), w);

    m_polishModel = new QLineEdit(AppSettings::polishModelPath(), w);
    m_polishModel->setPlaceholderText(
        QStringLiteral("字幕校对模型 *.gguf（推荐 Qwen2.5-1.5B-Instruct）"));
    addBrowseRow(m_polishModel, QStringLiteral("校对模型"),
                 QStringLiteral("GGUF 模型 (*.gguf);;所有文件 (*)"), w);

    m_summaryModel = new QLineEdit(AppSettings::summaryModelPath(), w);
    m_summaryModel->setPlaceholderText(
        QStringLiteral("内容总结模型 *.gguf（推荐 Qwen2.5-3B：快/内存小；7B 更准需更大内存）"));
    addBrowseRow(m_summaryModel, QStringLiteral("总结模型"),
                 QStringLiteral("GGUF 模型 (*.gguf);;所有文件 (*)"), w);

    m_autoPolish = AppSettings::autoPolishSubtitles();
    {
        auto *ap = new QCheckBox(
            QStringLiteral("识别窗口完成后自动 LLM 校对字幕（还原错别字、补标点）"), w);
        ap->setChecked(m_autoPolish);
        form->addRow(QStringLiteral(""), ap);
        connect(ap, &QCheckBox::toggled, this, [this](bool on) { m_autoPolish = on; });
    }

    // ---- 音频降噪：算法/强度全局档位，播放副本与导出共用同一份滤镜链 ----
    form->addRow(QStringLiteral(""), new QLabel(QStringLiteral("音频降噪"), w));
    m_denoiseMode = new QComboBox(w);
    m_denoiseMode->addItem(QStringLiteral("标准（afftdn，稳态噪声/音乐类适用，零模型）"));
    m_denoiseMode->addItem(QStringLiteral("AI 增强（arnndn，语音网课，键盘声等非稳态噪声）"));
    m_denoiseMode->setCurrentIndex(AppSettings::denoiseMode() == QStringLiteral("ai") ? 1 : 0);
    form->addRow(QStringLiteral("降噪算法"), m_denoiseMode);

    m_denoiseStrength = new QComboBox(w);
    m_denoiseStrength->addItems({QStringLiteral("轻（保留更多原声细节）"),
                                 QStringLiteral("中（默认）"),
                                 QStringLiteral("强（安静环境听感更净）")});
    const QString st = AppSettings::denoiseStrength();
    m_denoiseStrength->setCurrentIndex(st == QStringLiteral("light")   ? 0
                                       : st == QStringLiteral("strong") ? 2
                                                                        : 1);
    form->addRow(QStringLiteral("降噪强度"), m_denoiseStrength);

    m_denoiseModel = new QLineEdit(AppSettings::denoiseModelPath(), w);
    m_denoiseModel->setPlaceholderText(
        QStringLiteral("rnnoise 模型 *.rnnn；留空自动在 tools/rnnoise 查找（AI 档用）"));
    form->addRow(QStringLiteral("降噪模型"), m_denoiseModel);
    {
        auto *dTip = new QLabel(
            QStringLiteral("降噪作用于播放副本与导出，画面始终原样。AI 档是语音专用模型，"
                           "音乐会被误压——音乐类视频请用标准档。"),
            w);
        dTip->setWordWrap(true);
        form->addRow(QStringLiteral(""), dTip);
    }

    auto *tip = new QLabel(
        QStringLiteral("SenseVoice：中文最准最快（约 17 倍实时）；模型/词表路径可任意指定，"
                       "后续新增语言模型时在文件选择器里选中即可，无需改动程序。\n"
                       "Whisper：多语言识别，ggml 模型按需更换（如英文专用模型）；"
                       "下载慢可用镜像站 hf-mirror.com。\n"
                       "大模型（llama-cli + GGUF）：字幕校正在整片识别完毕后自动后台执行；"
                       "内容总结走「在线 API」页的云端免费大模型（需填 Key），本地模型仅在显式切换后使用。\n"
                       "留空的路径项将自动在程序目录 tools/ 下查找。"),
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

    // 字体（字族）：只提供系统自带/免费可商用的常用字体，避免误选商用字体带来版权问题
    m_fontFamily = AppSettings::subtitleFontFamily();
    {
        auto *fc = new QComboBox(w);
        const QStringList whitelist{
            QStringLiteral("微软雅黑"), QStringLiteral("黑体"),
            QStringLiteral("宋体"),     QStringLiteral("楷体"),
            QStringLiteral("仿宋"),     QStringLiteral("Arial"),
            QStringLiteral("Segoe UI")};
        fc->addItems(whitelist);
        if (!m_fontFamily.isEmpty()) {
            if (whitelist.contains(m_fontFamily)) {
                fc->setCurrentText(m_fontFamily);
            } else {
                // 兼容旧配置：当前值不在白名单时临时加进列表，改动后即切换到白名单字体
                fc->insertItem(0, m_fontFamily);
            }
        }
        form->addRow(QStringLiteral("字体"), fc);
        connect(fc, &QComboBox::currentTextChanged, this,
                [this](const QString &t) { m_fontFamily = t; });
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
                [this](int v) { m_fontSize = v; });
    }

    // 一个颜色选择行辅助：label 绑定到成员 QColor
    auto addColorRow = [this, form, w](const QString &label, QColor &ref,
                                       const QString &title) {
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
        connect(btn, &QPushButton::clicked, this, [this, &ref, updateSwatch, title]() {
            const QColor c = QColorDialog::getColor(ref, this, title);
            if (c.isValid()) {
                ref = c;
                updateSwatch();
            }
        });
    };

    m_textColor = AppSettings::subtitleTextColor();
    addColorRow(QStringLiteral("字幕颜色"), m_textColor, QStringLiteral("选择字幕颜色"));
    m_keywordColor = AppSettings::subtitleKeywordColor();
    addColorRow(QStringLiteral("关键词颜色"), m_keywordColor, QStringLiteral("选择关键词高亮颜色"));
    m_markerColor = AppSettings::clipMarkerColor();
    addColorRow(QStringLiteral("断点颜色"), m_markerColor, QStringLiteral("选择断点标记颜色"));

    form->addRow(QStringLiteral(""),
                 new QLabel(QStringLiteral("字幕为透明背景；断点/关键词颜色作用于进度条标记与字幕强调。"), w));
    return w;
}

QWidget *SettingsDialog::makeSilencePage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setContentsMargins(16, 16, 16, 16);

    auto *noise = new QSpinBox(w);
    noise->setRange(-60, -20);
    noise->setSingleStep(5);
    noise->setSuffix(QStringLiteral(" dB"));
    noise->setValue(qRound(AppSettings::silenceNoiseDb()));
    auto *minSec = new QDoubleSpinBox(w);
    minSec->setRange(0.1, 2.0);
    minSec->setSingleStep(0.1);
    minSec->setSuffix(QStringLiteral(" 秒"));
    minSec->setValue(AppSettings::silenceMinSeconds());
    form->addRow(QStringLiteral("判定为静音的噪声门限"), noise);
    form->addRow(QStringLiteral("最短静音时长"), minSec);
    form->addRow(QStringLiteral(""),
                 new QLabel(QStringLiteral("数值越大（越接近 0）判定越宽松；门限过宽会漏检细弱人声后的停顿。"), w));

    m_noiseDb = noise->value();
    m_minSec = minSec->value();
    connect(noise, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int v) { m_noiseDb = v; });
    connect(minSec, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double v) { m_minSec = v; });
    return w;
}

// 在线大模型 API（内容总结专用页，与本地引擎分开）：
// 默认免费大模型 = 智谱 GLM-4-Flash（bigmodel.cn 注册即得免费 Key）。
// 任何 OpenAI 兼容服务均可（DeepSeek/Kimi/SiliconFlow…），请求失败自动回退本地模型。
QWidget *SettingsDialog::makeApiPage()
{
    auto *w = new QWidget(this);
    auto *form = new QFormLayout(w);
    form->setLabelAlignment(Qt::AlignRight);

    auto *head = new QLabel(
        QStringLiteral("内容总结走在线大模型 API；本地模型（通用/引擎页）作为离线兜底。"), w);
    form->addRow(QStringLiteral(""), head);

    m_llmProvider = new QComboBox(w);
    m_llmProvider->addItem(QStringLiteral("在线 API（默认，免费大模型）"));
    m_llmProvider->addItem(QStringLiteral("仅本地模型（完全离线，不访问网络）"));
    m_llmProvider->setCurrentIndex(AppSettings::llmProvider() == QStringLiteral("openai") ? 0 : 1);
    form->addRow(QStringLiteral("总结引擎"), m_llmProvider);

    m_apiBase = new QLineEdit(AppSettings::llmApiBase(), w);
    m_apiBase->setPlaceholderText(
        QStringLiteral("默认智谱 https://open.bigmodel.cn/api/paas/v4；可填任意 OpenAI 兼容地址"));
    form->addRow(QStringLiteral("API 地址"), m_apiBase);

    m_apiKey = new QLineEdit(AppSettings::llmApiKey(), w);
    m_apiKey->setEchoMode(QLineEdit::Password);
    m_apiKey->setPlaceholderText(
        QStringLiteral("粘贴 API Key（智谱注册即得免费 Key）；留空自动改用本地模型"));
    form->addRow(QStringLiteral("API Key"), m_apiKey);

    m_apiModel = new QLineEdit(AppSettings::llmApiModel(), w);
    m_apiModel->setPlaceholderText(QStringLiteral("默认 glm-4-flash（免费）；可换任意在线模型名"));
    form->addRow(QStringLiteral("模型名"), m_apiModel);

    auto *tip = new QLabel(
        QStringLiteral("内容总结默认走云端免费 API（智谱 GLM-4-Flash，open.bigmodel.cn 注册即得"
                       "免费 Key），长视频总结分块请求、速度快不吃本机内存。\n"
                       "未配置 Key 时点生成总结会明确提示；请求失败也会直接报错（检查网络/Key），"
                       "不会偷偷改用本地模型。\n"
                       "「仅本地模型」为完全离线选项（比赛演示用），走通用页的本地大模型。"),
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
    table->setHorizontalHeaderLabels({QStringLiteral("动作"), QStringLiteral("快捷键"),
                                      QStringLiteral("说明")});
    table->verticalHeader()->setVisible(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    for (int i = 0; i < m_shortcuts.size(); ++i) {
        const ShortcutRow &r = m_shortcuts.at(i);
        table->setItem(i, 0, new QTableWidgetItem(r.action));
        table->setItem(i, 1, new QTableWidgetItem(r.key));
        table->setItem(i, 2, new QTableWidgetItem(r.description));
    }
    lay->addWidget(table, 1);
    lay->addWidget(new QLabel(QStringLiteral("快捷键当前不可在界面自定义，便于稳定记忆。"), w));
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
                       : ei == 2 ? QStringLiteral("whisper")
                       : ei == 3 ? QStringLiteral("mock")
                                 : QStringLiteral("auto"));
    s.setValue(QStringLiteral("asr/model"), m_svModel->text().trimmed());
    s.setValue(QStringLiteral("asr/tokens"), m_svTokens->text().trimmed());
    s.setValue(QStringLiteral("whisper/cli"), m_whisperCli->text().trimmed());
    s.setValue(QStringLiteral("whisper/model"), m_whisperModel->text().trimmed());
    s.setValue(QStringLiteral("llm/cli"), m_llamaCli->text().trimmed());
    s.setValue(QStringLiteral("llm/polishModel"), m_polishModel->text().trimmed());
    s.setValue(QStringLiteral("llm/summaryModel"), m_summaryModel->text().trimmed());
    s.setValue(QStringLiteral("llm/autoPolish"), m_autoPolish);
    s.setValue(QStringLiteral("llm/provider"),
               m_llmProvider && m_llmProvider->currentIndex() == 0
                   ? QStringLiteral("openai")
                   : QStringLiteral("local"));
    s.setValue(QStringLiteral("llm/apiBase"), m_apiBase ? m_apiBase->text().trimmed() : QString());
    s.setValue(QStringLiteral("llm/apiKey"), m_apiKey ? m_apiKey->text().trimmed() : QString());
    s.setValue(QStringLiteral("llm/apiModel"),
               m_apiModel ? m_apiModel->text().trimmed() : QString());
    s.setValue(QStringLiteral("denoise/mode"),
               m_denoiseMode && m_denoiseMode->currentIndex() == 1 ? QStringLiteral("ai")
                                                                   : QStringLiteral("standard"));
    s.setValue(QStringLiteral("denoise/strength"),
               !m_denoiseStrength ? QStringLiteral("medium")
                     : m_denoiseStrength->currentIndex() == 0   ? QStringLiteral("light")
                     : m_denoiseStrength->currentIndex() == 2   ? QStringLiteral("strong")
                                                                : QStringLiteral("medium"));
    s.setValue(QStringLiteral("denoise/model"),
               m_denoiseModel ? m_denoiseModel->text().trimmed() : QString());
    s.setValue(QStringLiteral("subtitle/fontFamily"), m_fontFamily);
    s.setValue(QStringLiteral("subtitle/textColor"), m_textColor);
    s.setValue(QStringLiteral("subtitle/fontSize"), m_fontSize);
    s.setValue(QStringLiteral("subtitle/keywordColor"), m_keywordColor);
    s.setValue(QStringLiteral("clip/markerColor"), m_markerColor);
    s.setValue(QStringLiteral("silence/noiseDb"), m_noiseDb);
    s.setValue(QStringLiteral("silence/minSeconds"), m_minSec);
    emit settingsApplied();
}
