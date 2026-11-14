#include "pdfocr.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QNetworkReply>
#include <algorithm>

namespace {

// 视觉模型单请求：图数 ≤5（glm-4v-flash 硬上限，8 张实测 HTTP 400）、输出 ≤1024
//（2026-11-14 真链路 HTTP 400 实锤："max_tokens参数非法：限制数值范围[1,1024]"，
// 旧值 2048 使扫描页 OCR 兜底全灭）→ 页/请求由 4 降为 2（2×400 字≈480 tok 留余量）
constexpr int kPagesPerRequest = 2;
// 每页文字提取上限（提示词约束）：文档页比视频帧文字密，放宽到 400 字/页
constexpr int kCharsPerPage = 400;
constexpr int kMaxTokensPerRequest = 1024;

QString buildOcrPrompt(int pageCount)
{
    return QStringLiteral(
               "你是文档页面文字提取助手。下面按顺序给出同一份 PDF 文档（讲义/论文）的 %1 页图片。\n"
               "请逐页提取页面上的文字（标题/正文/公式/图表标注），"
               "严格只按以下格式输出，不要任何解释：\n"
               "1: 第一页提取到的文字（一行内，%2字以内）\n"
               "2: 第二页的文字\n"
               "…\n"
               "某页没有可提取的文字（封面/空白页/纯图片无文字），该行就写：无\n\n"
               "注意：数字用半角；公式用普通字符书写（如 x^2、H2O、β1），"
               "不要用上下标等特殊字符。")
        .arg(pageCount)
        .arg(kCharsPerPage);
}

} // namespace

PdfOcr::PdfOcr(QObject *parent)
    : QObject(parent)
{
}

PdfOcr::~PdfOcr()
{
    stop();
}

bool PdfOcr::available() const
{
    // 主 Key 或独立视觉 Key 任一已配即可（postVisionChat 的视觉 Key 留空跟随主 Key）
    return !AppSettings::llmApiKey().isEmpty() || !AppSettings::visionApiKey().isEmpty();
}

void PdfOcr::stop()
{
    ++m_generation;
    m_pages.clear();
    m_results.clear();
    m_batchIndex = 0;
    m_batchCount = 0;
    m_busy = false;
    if (m_reply) {
        LlmUtils::cancelReply(m_reply); // finished 回调里由 LlmUtils deleteLater
        m_reply = nullptr;
    }
}

void PdfOcr::startAsync(const QString &pdfPath, const QVector<Page> &pages)
{
    if (pdfPath.isEmpty() || pages.isEmpty())
        return;
    if (m_busy) {
        emit failed(pdfPath, QStringLiteral("已有扫描页识别在跑"));
        return;
    }
    if (!available()) {
        emit failed(pdfPath, QStringLiteral("未配置在线 API Key，无法识别扫描页文字"));
        return;
    }
    m_busy = true;
    m_path = pdfPath;
    m_pages = pages;
    // 页号递增排序（渲染方按页序产出，这里兜底保证批次顺序稳定）
    std::sort(m_pages.begin(), m_pages.end(),
              [](const Page &a, const Page &b) { return a.first < b.first; });
    m_results.clear();
    m_batchIndex = 0;
    m_batchCount = (m_pages.size() + kPagesPerRequest - 1) / kPagesPerRequest;
    const int gen = ++m_generation;
    Q_UNUSED(gen);
    requestNext();
}

void PdfOcr::requestNext()
{
    const int gen = m_generation.load();
    if (m_batchIndex * kPagesPerRequest >= m_pages.size()) {
        finishOk(m_results);
        return;
    }
    const int batchNo = m_batchIndex + 1;
    if (m_batchCount > 1)
        emit stateChanged(QStringLiteral("识别扫描页文字… 第 %1/%2 批").arg(batchNo).arg(m_batchCount));

    const int from = m_batchIndex * kPagesPerRequest;
    const int count = qMin(kPagesPerRequest, m_pages.size() - from);
    const QVector<Page> batch = m_pages.mid(from, count);
    ++m_batchIndex;

    QStringList paths;
    paths.reserve(batch.size());
    for (const Page &p : batch)
        paths << p.second;

    auto okGuard = [this, gen, batch](const QString &out) {
        if (gen != m_generation.load())
            return;
        // 行号 → 页文字（"1: 文字"格式，天然跳过响应里的杂行；"无"表示无可提取文字）
        const auto map = LlmUtils::parseNumberedLineMap(out);
        for (int i = 0; i < batch.size(); ++i) {
            const QString text = map.value(i + 1).trimmed();
            if (!text.isEmpty() && text != QLatin1String("无"))
                m_results.append({ batch.at(i).first, text });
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
    params.model = AppSettings::llmApiVisionModel(); // 空=端点层兜底 glm-4v-flash
    m_reply = LlmUtils::postVisionChat(buildOcrPrompt(batch.size()), paths, params, okGuard,
                                       failGuard);
}

void PdfOcr::finishOk(const QVector<QPair<int, QString>> &texts)
{
    // finish 只由 requestNext 在同代次里调用（stop() 会 ++代次 使后续 requestNext 不再跑）
    m_busy = false;
    emit finished(m_path, texts);
}

void PdfOcr::finishFail(const QString &reason)
{
    m_busy = false;
    Logger::instance().warn(QStringLiteral("扫描页 OCR 失败：%1").arg(reason));
    emit failed(m_path, reason);
}
