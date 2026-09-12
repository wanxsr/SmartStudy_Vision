// ===== 设置对话框（M7）：通用/引擎、字幕、静音检测参数、快捷键 4 页。
//        设置经 QSettings 持久化；模块通过下方 free getter 读取，未配置时返回合理默认。
#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include <QColor>
#include <QDialog>

#include <QList>

class QCheckBox;
class QLabel;
class QSpinBox;
class QComboBox;
class QLineEdit;
class QTabWidget;

// ---------- 供各模块读取的持久化配置（懒加载默认值） ----------
namespace AppSettings {
QString ffmpegPath();              // 为空表示自动搜索
QColor subtitleTextColor();        // 字幕文字颜色(默认白)
int subtitleFontSize();            // 字幕字号(px)
QString subtitleFontFamily();      // 字幕字体(空=系统默认)
QColor subtitleKeywordColor();     // 字幕“关键词高亮”颜色(默认金)
QColor clipMarkerColor();          // 进度条断点标记颜色(默认金)
double silenceNoiseDb();           // 静音检测噪声门限（dB，负值）
double silenceMinSeconds();        // 静音最短时长（秒）
QString asrEngine();               // 语音识别引擎: auto/sensevoice/whisper/mock（默认 auto）
QString senseVoiceModelPath();     // SenseVoice 模型(.onnx)路径(空=自动在 tools/sherpa 找)
QString senseVoiceTokensPath();    // SenseVoice 词表(tokens.txt)路径(空=自动找)
QString whisperCliPath();          // whisper-cli 可执行文件路径(空=自动在 PATH 找)
QString whisperModelPath();        // ggml 模型文件(.bin)路径(空=未配置)
bool autoRecognizeSubtitles();     // 导入/打开视频后是否自动识别字幕(默认开)
int seekStepSeconds();             // ←/→ 快进快退步长(秒, 5~30, 默认 10)
bool subtitleOutline();            // 字幕描边(默认关)
int subtitleBgOpacity();           // 字幕底条不透明度 0~80%(默认 0)
int subtitleBottomMargin();        // 字幕底部额外边距 px 0~200(默认 0)
int subtitleWeight();              // 字幕字重 400/600/700(默认 600 半粗)
int silenceKeepMarginMs();         // 导出切静音时每段保留缓冲 ms(默认 150)
QString llamaCliPath();            // llama-cli 可执行文件(空=自动在 tools/llama 找)
QString polishModelPath();         // 字幕校对模型 GGUF(空=自动找, 默认 1.5B)
QString summaryModelPath();        // 智能总结模型 GGUF(空=自动找, 默认 7B 等非 1.5B)
bool autoPolishSubtitles();        // 识别窗口完成后是否自动 LLM 校对(默认开)
QString llmProvider();             // LLM 提供方: "local"(默认, llama-cli) / "openai"(兼容 API)
QString llmApiBase();              // OpenAI 兼容 API 地址(base_url, 如 https://api.xxx/v1)
QString llmApiKey();               // API Key
QString llmApiModel();             // 在线模型名
QString llmApiVisionModel();       // 视觉模型名(默认 glm-4v-flash，免费图像理解)
QString denoiseMode();             // 音频降噪算法: "standard"(默认, afftdn) / "ai"(arnndn)
QString denoiseStrength();         // 降噪强度: "light"/"medium"(默认)/"strong"
QString denoiseModelPath();        // rnnoise 模型路径(空=自动在 tools/rnnoise 找)
}

// 快捷键表一行
struct ShortcutRow
{
    QString action;
    QString key;
    QString description;
};

class SettingsDialog : public QDialog
{
    Q_OBJECT
public:
    explicit SettingsDialog(const QList<ShortcutRow> &shortcuts, QWidget *parent = nullptr);

    void selectTab(int index); // 打开时定位到指定页（0 通用 1 字体 2 静音 3 在线API 4 快捷键）

signals:
    void settingsApplied();

private:
    void save();
    QWidget *makeGeneralPage();
    QWidget *makeSubtitlePage();
    QWidget *makeSilencePage();
    QWidget *makeApiPage();     // 在线大模型 API（内容总结；与本地引擎分开成页）
    QWidget *makeShortcutsPage();

    QTabWidget *m_tabs = nullptr;
    bool m_autoRecogSubs = true;        // 自动识别字幕（导入/打开视频时）
    int m_seekStep = 10;                // 快进/快退步长（秒，5~30）
    QLineEdit *m_ffmpeg = nullptr;
    QComboBox *m_engineCombo = nullptr; // 0 auto / 1 sensevoice / 2 whisper / 3 mock
    QLineEdit *m_svModel = nullptr;     // SenseVoice 模型路径（可指向任意 .onnx，含后续新增语言模型）
    QLineEdit *m_svTokens = nullptr;    // SenseVoice tokens.txt 路径
    QLineEdit *m_whisperCli = nullptr;
    QLineEdit *m_whisperModel = nullptr;
    QLineEdit *m_llamaCli = nullptr;      // llama-cli.exe 路径（空=自动在 tools/llama 找）
    QLineEdit *m_polishModel = nullptr;   // 字幕校对模型 GGUF
    QLineEdit *m_summaryModel = nullptr;  // 智能总结模型 GGUF
    bool m_autoPolish = true;             // 自动 LLM 校对字幕
    QComboBox *m_llmProvider = nullptr;   // 0 本地 llama.cpp / 1 OpenAI 兼容 API
    QLineEdit *m_apiBase = nullptr;       // 在线 API base_url
    QLineEdit *m_apiKey = nullptr;        // 在线 API Key
    QLineEdit *m_apiModel = nullptr;      // 在线模型名
    QLineEdit *m_apiVisionModel = nullptr; // 视觉模型名（断点画面总结用）
    QComboBox *m_weightCombo = nullptr;    // 字重
    QCheckBox *m_outlineChk = nullptr;     // 描边
    QSpinBox *m_bgOpacitySpin = nullptr;   // 底条不透明度
    QSpinBox *m_marginSpin = nullptr;      // 底部边距
    QLabel *m_fontPreview = nullptr;       // 字体页实时预览
    QComboBox *m_sensCombo = nullptr;      // 静音检测灵敏度
    QSpinBox *m_keepMarginSpin = nullptr;  // 导出切静音保留缓冲
    bool m_outline = false;
    int m_bgOpacity = 0;
    int m_margin = 0;
    int m_weight = 600;
    int m_keepMargin = 150;
    void updateFontPreview();
    QComboBox *m_denoiseMode = nullptr;     // 0 标准 afftdn / 1 AI arnndn
    QComboBox *m_denoiseStrength = nullptr; // 0 轻 / 1 中 / 2 强
    QLineEdit *m_denoiseModel = nullptr;    // rnnoise 模型路径
    QString m_fontFamily;
    QColor m_textColor = Qt::white;
    int m_fontSize = 22;
    QColor m_keywordColor = QColor(QStringLiteral("#FFD700"));
    QColor m_markerColor = QColor(QStringLiteral("#FFD700"));
    double m_noiseDb = -35.0;
    double m_minSec = 0.6;
    QList<ShortcutRow> m_shortcuts;
};

#endif // SETTINGSDIALOG_H
