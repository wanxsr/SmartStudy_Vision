// ===== 设置对话框：通用/引擎、字体、静音检测、降噪、画质、在线 API、快捷键 7 页。
//        设置经 QSettings 持久化；模块通过下方 free getter 读取，未配置时返回合理默认。
#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include <QColor>
#include <QDialog>

#include <QList>
#include <functional>

#include "theme.h"
#include "videoenhancer.h"

class QCheckBox;
class QLabel;
class QSlider;
class QSpinBox;
class QComboBox;
class QLineEdit;
class QTabWidget;
class QTimer;

// ---------- 供各模块读取的持久化配置（懒加载默认值） ----------
namespace AppSettings {
QString ffmpegPath();              // 为空表示自动搜索
QColor subtitleTextColor();        // 字幕文字颜色(默认白)
int subtitleFontSize();            // 字幕字号(px)
QString subtitleFontFamily();      // 字幕字体(空=系统默认)
QColor subtitleKeywordColor();     // 字幕“关键词高亮”颜色(默认金)
QColor clipMarkerColor();          // 手动断点展示色(默认金；关键词/场景/AI 断点为固定类型色)
double silenceNoiseDb();           // 静音检测噪声门限（dB，负值）
double silenceMinSeconds();        // 静音最短时长（秒）
QString asrEngine();               // 语音识别引擎: auto/sensevoice/mock（默认 auto）
QString senseVoiceModelPath();     // SenseVoice 模型(.onnx)路径(空=自动在 tools/sherpa 找)
QString senseVoiceTokensPath();    // SenseVoice 词表(tokens.txt)路径(空=自动找)
int asrSpeechGateDb();             // 识别前人声判定门限 dB：-40 高灵敏/-30 标准/-20 强过滤(默认 -30)
QString asrLanguage();             // 识别语言 auto/zh/en/ja/ko(默认 auto 交模型自动检测；粤语选项已取消)
bool autoRecognizeSubtitles();     // 导入/打开视频后是否自动识别字幕(默认开)
int seekStepSeconds();             // ←/→ 快进快退步长(秒, 5~30, 默认 10)
bool subtitleOutline();            // 字幕描边(默认关)
int subtitleBgOpacity();           // 字幕底条不透明度 0~80%(默认 0)
int subtitleBottomMargin();        // 字幕底部额外边距 px 0~200(默认 0)
int subtitleWeight();              // 字幕字重 400/600/700(默认 600 半粗)
int silenceKeepMarginMs();         // 导出切静音时每段保留缓冲 ms(默认 150)
QString llamaCliPath();            // llama-cli 可执行文件(空=自动在 tools/llama 找)
QString polishModelPath();         // 字幕校对模型 GGUF(空=自动找, 默认 1.5B)
bool autoPolishSubtitles();        // 识别窗口完成后是否自动 LLM 校对(默认开)
QString llmApiBase();              // OpenAI 兼容 API 地址(base_url, 如 https://api.xxx/v1)
QString llmApiKey();               // API Key
QString llmApiModel();             // 在线模型名
QString llmApiVisionModel();       // 视觉模型名(默认 glm-4v-flash，免费图像理解)
QString denoiseMode();             // 音频降噪算法: "standard"(afftdn, 音乐类适用) / "ai"(默认, arnndn)
QString denoiseStrength();         // 降噪强度: "light"/"medium"(默认)/"strong"
QString denoiseModelPath();        // rnnoise 模型路径(空=自动在 tools/rnnoise 找)
QString obsidianVault();           // Obsidian Vault 目录(知识卡片导出; 空=未配置)
bool autoExportCards();            // 生成知识卡片后是否自动导出到 Obsidian(默认关)
bool cardsWithFrames();            // 生成知识卡片时是否结合断点画面(默认开)

// 画质增强四段（实时预览，OpenCV 实现）：各段开关 + 强度 0~100
bool enhanceVividOn();   int enhanceVividStrength();   // 色彩(对比度+饱和度)
bool enhanceDenoiseOn(); int enhanceDenoiseStrength(); // 双边降噪(半分辨率)
bool enhanceToneOn();    int enhanceToneStrength();    // 亮度(CLAHE+Gamma)
bool enhanceSharpenOn(); int enhanceSharpenStrength(); // 锐化(unsharp)
QString enhanceMode();   // 增强模式: "agent"(默认, 画质Agent自动调参) / "manual"(滑杆直控)

// AI 画质副本 / 真链导出（Remaster 管线）：这些键同时参与副本缓存指纹（改动即失效重建）
bool remasterTemporalOn();     int remasterTemporalStrength(); // 时域降噪(0~100，副本默认开)
bool remasterDeband();         bool remasterDeblock();         // 去色带/去块（编码侧软滤镜）
bool remasterSrOn();           QString remasterSrModel();      // AI 超分开关与完整模型名
int  remasterSrTile();                                         // ncnn tile(0=auto，显存紧张用 256)
bool remasterInterpOn();       double remasterInterpFps();     // AI 插帧开关与目标帧率
bool remasterNlmeansOn();                                      // GPU 精降噪(nlmeans_vulkan，默认关)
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
    // 设置页索引：与构造函数里 addPage 的构建顺序一一对应。
    // 此前主窗口用 0/1/2/.../7 裸数字调 selectTab，插页/调序即全错；现统一用枚举。
    enum Page
    {
        PageGeneral = 0,   // 通用/引擎
        PageSubtitle,      // 字体（字幕样式）
        PageSilence,       // 静音检测
        PageDenoise,       // 降噪
        PageEnhance,       // 画质
        PageApi,           // 在线 API
        PageShortcuts,     // 快捷键
        PageCards          // 知识卡片
    };

    explicit SettingsDialog(const QList<ShortcutRow> &shortcuts, QWidget *parent = nullptr);

    void selectTab(int index); // 打开时定位到指定页（见 Page 枚举）
    void selectPage(Page p) { selectTab(static_cast<int>(p)); } // 枚举版（新增代码用这个）
    // 画质 Agent 实时状态文本来源（主窗口注入，0.5s 轮询显示在「画质」页）
    void setAgentStatusProvider(std::function<QString()> provider) { m_agentStatusProvider = std::move(provider); }
    // 画质预览：原帧来源（播放器最近一帧；空=用内置示例画面）与 Agent 当前参数
    void setEnhancePreviewSourceProvider(std::function<QImage()> provider) { m_previewSourceProvider = std::move(provider); }
    void setAgentOptionsProvider(std::function<VideoFx::Options()> provider) { m_agentOptionsProvider = std::move(provider); }
    // 滑杆跟随 Agent：Agent 参数变化时刷新四段滑杆/开关（随 AI 变化）；用户手动改动滑杆即停跟随
    void pushAgentOptionsToStages(const VideoFx::Options &opt);
    bool userTouchedStages() const { return !m_followAgent; } // 用户是否动过滑杆（微调判定）
    bool stageTouched(int idx) const // 该段是否被用户改过（保存时按段下发微调值）
    {
        return idx >= 0 && idx < 4 && m_stageTouched[idx];
    }
    bool autoRestoreRequested() const { return m_autoRestore; } // 「恢复全自动」被点击（主窗口清偏移）
    void setFollowAgentInitial(bool follow) // 打开时按当前是否有微调偏移初始化跟随态
    {
        m_followAgent = follow;
        updateFollowHint();
    }

signals:
    void settingsApplied();
    void denoiseSettingsChanged(); // 降噪算法/强度/模型相对保存前有变化（主窗口对当前视频重建副本）

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override; // 画质预览图随标签尺寸变化重采样

private:
    void save();
    QWidget *makeGeneralPage();
    QWidget *makeSubtitlePage();
    QWidget *makeSilencePage();
    QWidget *makeDenoisePage();  // 音频降噪独立成页
    QWidget *makeEnhancePage();  // 画质增强（实时预览，OpenCV 四段）
    QWidget *makeApiPage();     // 在线大模型 API（内容总结；与本地引擎分开成页）
    QWidget *makeShortcutsPage();
    QWidget *makeCardsPage();   // 知识卡片（Obsidian Vault 目录 / 自动导出）

    QTabWidget *m_tabs = nullptr;
    bool m_autoRecogSubs = true;        // 自动识别字幕（导入/打开视频时）
    int m_seekStep = 10;                // 快进/快退步长（秒，5~30）
    QLineEdit *m_ffmpeg = nullptr;
    QComboBox *m_engineCombo = nullptr; // 0 auto / 1 sensevoice / 2 mock
    QComboBox *m_svModel = nullptr;     // SenseVoice 模型下拉（自动发现 tools/sherpa 下 .onnx）
    QLineEdit *m_svTokens = nullptr;    // SenseVoice tokens.txt 路径
    QComboBox *m_speechGate = nullptr;  // ASR 人声判定灵敏度（-40/-30/-20 三档）
    QComboBox *m_asrLang = nullptr;     // 识别语言（zh/en/ja/ko/yue）
    QLineEdit *m_llamaCli = nullptr;      // llama-cli.exe 路径（空=自动在 tools/llama 找）
    QComboBox *m_polishModel = nullptr;   // 字幕校对模型下拉（自动发现 tools/llama 下 .gguf）
    bool m_autoPolish = true;             // 自动 LLM 校对字幕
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
    // 画质增强四段（开关+强度滑杆）
    QCheckBox *m_enVividChk = nullptr;
    QCheckBox *m_enDenoiseChk = nullptr;
    QCheckBox *m_enToneChk = nullptr;
    QCheckBox *m_enSharpenChk = nullptr;
    QSpinBox *m_enVividSpin = nullptr;
    QSpinBox *m_enDenoiseSpin = nullptr;
    QSpinBox *m_enToneSpin = nullptr;
    QSpinBox *m_enSharpenSpin = nullptr;
    QComboBox *m_enhanceMode = nullptr; // 增强：智能 Agent / 手动
    QLabel *m_agentStatusLabel = nullptr;   // 画质 Agent 实时状态（0.5s 轮询）
    QTimer *m_agentPollTimer = nullptr;
    std::function<QString()> m_agentStatusProvider; // 主窗口注入的状态文本来源
    // 画质预览（增强前/后双图）：滑杆即时生效，无需退出设置看视频
    QLabel *m_previewBefore = nullptr;
    QLabel *m_previewAfter = nullptr;
    QLabel *m_previewCaption = nullptr;
    QLabel *m_previewLeftCap = nullptr;  // 预览左图标签（随模式变文案）
    QLabel *m_previewRightCap = nullptr; // 预览右图标签
    QLabel *m_followHint = nullptr; // 跟随状态提示（跟随 Agent / 已切手动）
    QSlider *m_stageSliders[4] = { nullptr, nullptr, nullptr, nullptr }; // 四段真滑杆
    std::function<QImage()> m_previewSourceProvider;         // 播放器最近原帧
    std::function<VideoFx::Options()> m_agentOptionsProvider; // Agent 当前参数（智能模式）
    void updateEnhancePreview();
    VideoFx::Options currentEnhanceOptions() const; // 本页四段滑杆的当前值（未保存也生效）
    bool m_followAgent = true;  // 滑杆跟随 Agent（用户手动改滑杆后置 false，本次对话期不再跟随）
    bool m_updatingFromAgent = false; // 回写滑杆期间抑制"用户改动"判定
    bool m_autoRestore = false; // 「恢复全自动」被点击
    bool m_stageTouched[4] = { false, false, false, false }; // 各段是否被用户改过
    void updateFollowHint();
    // AI 画质副本 / 真链导出（Remaster 管线）
    QCheckBox *m_rmTemporalChk = nullptr;
    QSpinBox *m_rmTemporalSpin = nullptr;
    QCheckBox *m_rmDebandChk = nullptr;
    QCheckBox *m_rmDeblockChk = nullptr;
    QCheckBox *m_rmNlmeansChk = nullptr;
    QCheckBox *m_rmSrChk = nullptr;
    QComboBox *m_rmSrModel = nullptr;
    QComboBox *m_rmSrTile = nullptr;
    QCheckBox *m_rmInterpChk = nullptr;
    QComboBox *m_rmInterpFps = nullptr;
    // 知识卡片（Obsidian 导出）
    QLineEdit *m_vaultEdit = nullptr;   // Vault 目录
    bool m_autoExportCards = false;     // 生成卡片后自动导出
    QCheckBox *m_cardsFramesChk = nullptr; // 结合断点画面（生成知识卡片时截帧配图）
    QString m_fontFamily;
    QColor m_textColor = Qt::white;
    int m_fontSize = 22;
    QColor m_keywordColor = Theme::colorGold();
    QColor m_markerColor = Theme::colorGold();
    double m_noiseDb = -35.0;
    double m_minSec = 0.6;
    QList<ShortcutRow> m_shortcuts;
};

#endif // SETTINGSDIALOG_H
