#include "keyframepicker.h"

#include "generationguard.h"
#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>

namespace {

// glm-4v-flash 单请求图片硬上限（超限服务端直接 HTTP 400"输入图片数量超过限制"——
// 断点多于 5 个时候选帧就超 5 张，曾导致知识文档/图文总结整链生成失败）
constexpr int kMaxImagesPerRequest = 5;
// 合并各批挑选结果后的全局上限（沿用原行为：最多选 5 张关键画面）
constexpr int kMaxPicksTotal = 5;

QString formatHms(qint64 ms)
{
    return LlmUtils::formatDuration(qMax<qint64>(0, ms / 1000));
}

} // namespace

// ---- 解析纯函数（供离线自测抽取）----
QVector<KeyframePick> KeyframeParse::parsePickResponse(const QString &text, int candidateCount,
                                                       int maxCount)
{
    QVector<KeyframePick> out;
    const int b = text.indexOf(QLatin1Char('['));
    const int e = text.lastIndexOf(QLatin1Char(']'));
    if (b < 0 || e <= b)
        return out;
    const QJsonArray arr = QJsonDocument::fromJson(text.mid(b, e - b + 1).toUtf8()).array();
    // 编号基预判：0 基下标不可能取到 candidateCount；出现即整表为 1 起编号（统一减一，
    // 不做逐条混合判定——那会把 1 起表的前几条错当 0 基吃掉）
    bool oneBased = false;
    for (const auto &v : arr) {
        if (v.toObject().value(QStringLiteral("idx")).toInt() == candidateCount) {
            oneBased = true;
            break;
        }
    }
    QSet<int> seen; // 同一下标去重（模型可能重复推荐）
    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        int cand = o.value(QStringLiteral("idx")).toInt();
        if (oneBased)
            cand -= 1;
        if (cand < 0 || cand >= candidateCount || seen.contains(cand))
            continue;
        KeyframePick pick;
        pick.candidateIndex = cand;
        pick.reason = o.value(QStringLiteral("reason")).toString().trimmed();
        if (pick.reason.isEmpty())
            pick.reason = QStringLiteral("关键内容画面");
        seen.insert(cand);
        out << pick;
        if (out.size() >= maxCount)
            break;
    }
    return out;
}

KeyframePicker::KeyframePicker(QObject *parent)
    : QObject(parent)
{
}

KeyframePicker::~KeyframePicker()
{
    stop();
}

bool KeyframePicker::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void KeyframePicker::pickAsync(const QString &videoPath,
                               const QVector<QPair<qint64, QString>> &candidates)
{
    stop();
    if (candidates.isEmpty()) {
        emit failed(videoPath, QStringLiteral("没有候选画面（先为视频添加断点）"));
        return;
    }
    m_busy = true;
    const int gen = m_generation.next();
    m_videoPath = videoPath;
    m_candidates = candidates;
    m_totalCandidates = candidates.size();
    m_batchIndex = 0;
    m_picked.clear();

    const int batchCount =
        (m_totalCandidates + kMaxImagesPerRequest - 1) / kMaxImagesPerRequest;
    if (batchCount > 1)
        emit stateChanged(QStringLiteral("AI 正在挑选关键画面…（共 %1 批）").arg(batchCount));
    else
        emit stateChanged(QStringLiteral("AI 正在挑选关键画面…"));
    runNextBatch(gen);
}

// 分批挑选：候选按时间顺序切成 ≤5 张/批（视觉模型单请求图上限），提示词带全局候选
// 编号、每批挑"至多 ceil(5/批数)"张（全局配额均摊，防止第一批抢走全部名额），逐批串行
// 请求；单批失败/不可解析跳过继续（部分结果优于全败），全部批次结束才收尾——合并后
// 仍截 kMaxPicksTotal 张。跨批不做二次融合：批内局部最优近似全局最优，候选最多 8 张
// （上游抓帧上限），批数 ≤2，近似损失可忽略。
void KeyframePicker::runNextBatch(int gen)
{
    if (gen != m_generation.current())
        return;
    if (m_batchIndex * kMaxImagesPerRequest >= m_totalCandidates) {
        // 全部批次结束：合并收尾
        m_busy = false;
        while (m_picked.size() > kMaxPicksTotal)
            m_picked.removeLast();
        if (m_picked.isEmpty()) {
            emit failed(m_videoPath,
                        QStringLiteral("AI 挑选结果不可解析或全部批次失败"));
            return;
        }
        emit finished(m_videoPath, m_picked);
        return;
    }

    const int from = m_batchIndex * kMaxImagesPerRequest;
    const int count = qMin(kMaxImagesPerRequest, m_totalCandidates - from);
    const int batchCount =
        (m_totalCandidates + kMaxImagesPerRequest - 1) / kMaxImagesPerRequest;
    const int perBatch = qMax(1, (kMaxPicksTotal + batchCount - 1) / batchCount);
    ++m_batchIndex;

    QString list;
    QStringList paths;
    for (int i = 0; i < count; ++i) {
        const auto &c = m_candidates.at(from + i);
        list += QStringLiteral("画面%1 [%2]\n")
                    .arg(from + i)
                    .arg(formatHms(c.first));
        paths << c.second;
    }

    const QString prompt = QStringLiteral(
        "这是一个教学视频按时间顺序截取的部分候选画面（编号从 0 开始、全局连续，"
        "每张对应一个重点片段开始附近的画面）。请挑出对**复习这门课最有价值**的至多 %1 张——"
        "优先选板书/PPT 完整、公式推导关键步、图表对比、总结页这类信息量大的画面；"
        "跳过转场、黑屏、人物特写等信息量低的画面。\n"
        "严格只输出一个 JSON 数组（不要解释、不要代码块标记）：\n"
        "[{\"idx\":画面编号,\"reason\":\"一句话说明这张画面为什么值得复习\"}]\n\n"
        "候选画面清单：\n%2").arg(perBatch).arg(list);

    LlmUtils::ChatParams params;
    params.model = AppSettings::llmApiVisionModel().isEmpty()
                       ? QStringLiteral("glm-4v-flash")
                       : AppSettings::llmApiVisionModel();
    params.maxNewTokens = 400;
    params.temperature = 0.2;
    params.stream = false;
    params.timeoutMs = 120000;

    m_reply = LlmUtils::postVisionChat(
        prompt, paths, params,
        [this, gen, perBatch](const QString &out) {
            if (gen != m_generation.current())
                return;
            m_reply = nullptr;
            m_picked += KeyframeParse::parsePickResponse(out, m_totalCandidates, perBatch);
            runNextBatch(gen);
        },
        [this, gen, batchNo = m_batchIndex](const QString &reason) {
            if (gen != m_generation.current())
                return;
            m_reply = nullptr;
            // 单批失败（网络/HTTP 错误）跳过继续：其余批次的结果仍可用
            Logger::instance().warn(QStringLiteral("关键画面挑选第 %1 批失败（跳过）：%2")
                                        .arg(batchNo)
                                        .arg(reason));
            runNextBatch(gen);
        });
    if (!m_reply) { // 请求未发出（图片全部打不开等）：跳过该批继续
        Logger::instance().warn(
            QStringLiteral("关键画面挑选第 %1 批请求未发出（候选图片不可读），跳过")
                .arg(m_batchIndex));
        runNextBatch(gen);
    }
}

void KeyframePicker::stop()
{
    m_generation.invalidate();
    if (m_reply) {
        LlmUtils::cancelReply(m_reply);
        m_reply = nullptr;
    }
    m_busy = false;
}
