#include "frameocr.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QNetworkReply>
#include <algorithm>

namespace {

// 视觉模型单请求最多 5 帧（kVisionMaxFrames，见 summarygenerator.h）——留 1 帧余量取 4
constexpr int kFramesPerRequest = 4;
// 每帧文字提取上限（提示词约束），控住整批输出在 kVisionMaxTokens 内
constexpr int kMaxTokensPerRequest = 1024;

QString buildOcrPrompt(int frameCount)
{
    return QStringLiteral(
        "你是画面文字提取助手。下面按时间顺序给出同一网课视频的 %1 帧画面。\n"
        "请逐帧提取画面中的文字（PPT 标题/正文/板书/公式/图表标注），"
        "严格只按以下格式输出，不要任何解释：\n"
        "1: 第一帧提取到的文字（一行内，%2字以内）\n"
        "2: 第二帧的文字\n"
        "…\n"
        "某帧没有可提取的文字，该行就写：无\n\n"
        "注意：数字用半角；公式用普通字符书写（如 x^2、H2O），不要用上下标特殊字符。")
        .arg(frameCount)
        .arg(200);
}

} // namespace

FrameOcr::FrameOcr(QObject *parent)
    : QObject(parent)
{
}

FrameOcr::~FrameOcr()
{
    stop();
}

bool FrameOcr::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void FrameOcr::stop()
{
    ++m_generation;
    m_frames.clear();
    m_results.clear();
    m_batchIndex = 0;
    m_batchCount = 0;
    m_busy = false;
    if (m_reply) {
        LlmUtils::cancelReply(m_reply); // finished 回调里由 LlmUtils deleteLater
        m_reply = nullptr;
    }
}

void FrameOcr::startAsync(const QString &videoPath, const QVector<Frame> &frames)
{
    if (videoPath.isEmpty() || frames.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有画面识别在跑"));
        return;
    }
    if (!available()) {
        emit failed(videoPath, QStringLiteral("未配置在线 API Key，无法识别画面文字"));
        return;
    }
    m_busy = true;
    m_path = videoPath;
    m_frames = frames;
    std::sort(m_frames.begin(), m_frames.end(),
              [](const Frame &a, const Frame &b) { return a.first < b.first; });
    m_results.clear();
    m_batchIndex = 0;
    m_batchCount = (m_frames.size() + kFramesPerRequest - 1) / kFramesPerRequest;
    const int gen = ++m_generation;
    Q_UNUSED(gen);
    requestNext();
}

void FrameOcr::requestNext()
{
    const int gen = m_generation.load();
    if (m_batchIndex * kFramesPerRequest >= m_frames.size()) {
        finish(m_results);
        return;
    }
    const int batchNo = m_batchIndex + 1;
    if (m_batchCount > 1)
        emit stateChanged(QStringLiteral("识别画面文字… 第 %1/%2 批").arg(batchNo).arg(m_batchCount));

    const int from = m_batchIndex * kFramesPerRequest;
    const int count = qMin(kFramesPerRequest, m_frames.size() - from);
    const QVector<Frame> batch = m_frames.mid(from, count);
    ++m_batchIndex;

    QStringList paths;
    paths.reserve(batch.size());
    for (const Frame &f : batch)
        paths << f.second;

    auto okGuard = [this, gen, batch](const QString &out) {
        if (gen != m_generation.load())
            return;
        // 行号 → 帧文字（parseNumberedLineMap 匹配 "1: 文字"，天然跳过 banner 等杂行）
        const auto map = LlmUtils::parseNumberedLineMap(out);
        for (int i = 0; i < batch.size(); ++i) {
            const QString text = map.value(i + 1).trimmed();
            if (!text.isEmpty() && text != QLatin1String("无"))
                m_results.append({batch.at(i).first, text});
        }
        requestNext();
    };
    auto failGuard = [this, gen](const QString &reason) {
        if (gen != m_generation.load())
            return;
        finishFail(QStringLiteral("%1（请检查网络与 API Key）").arg(reason));
    };

    LlmUtils::ChatParams params;
    params.maxNewTokens = kMaxTokensPerRequest;
    params.temperature = 0.1;
    // 视觉模型（设置可配，默认 glm-4v-flash，免费）
    params.model = AppSettings::llmApiVisionModel().isEmpty()
                       ? QStringLiteral("glm-4v-flash")
                       : AppSettings::llmApiVisionModel();
    m_reply = LlmUtils::postVisionChat(buildOcrPrompt(batch.size()), paths, params, okGuard,
                                       failGuard);
}

void FrameOcr::finish(const QVector<QPair<qint64, QString>> &texts)
{
    // finish 只由 requestNext 在同代次里调用（stop() 会 ++代次 使后续 requestNext 不再跑）
    m_busy = false;
    emit finished(m_path, texts);
}

void FrameOcr::finishFail(const QString &reason)
{
    m_busy = false;
    emit failed(m_path, reason);
}
