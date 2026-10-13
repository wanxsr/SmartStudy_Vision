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

    QString list;
    for (int i = 0; i < candidates.size(); ++i)
        list += QStringLiteral("画面%1 [%2]\n")
                    .arg(i)
                    .arg(formatHms(candidates.at(i).first));

    const QString prompt = QStringLiteral(
        "这是一个教学视频按时间顺序截取的 %1 张候选画面（编号从 0 开始，每张对应一个"
        "重点片段开始附近的画面）。请挑出对**复习这门课最有价值**的 3~5 张——优先选"
        "板书/PPT 完整、公式推导关键步、图表对比、总结页这类信息量大的画面；"
        "跳过转场、黑屏、人物特写等信息量低的画面。\n"
        "严格只输出一个 JSON 数组（不要解释、不要代码块标记）：\n"
        "[{\"idx\":画面编号,\"reason\":\"一句话说明这张画面为什么值得复习\"}]\n\n"
        "候选画面清单：\n%2").arg(candidates.size()).arg(list);

    LlmUtils::ChatParams params;
    params.model = AppSettings::llmApiVisionModel().isEmpty()
                       ? QStringLiteral("glm-4v-flash")
                       : AppSettings::llmApiVisionModel();
    params.maxNewTokens = 400;
    params.temperature = 0.2;
    params.stream = false;
    params.timeoutMs = 120000;

    QStringList paths;
    for (const auto &c : candidates)
        paths << c.second;

    emit stateChanged(QStringLiteral("AI 正在挑选关键画面…"));
    m_reply = LlmUtils::postVisionChat(
        prompt, paths, params,
        [this, gen, videoPath, count = candidates.size()](const QString &out) {
            if (gen != m_generation.current())
                return;
            m_reply = nullptr;
            m_busy = false;
            const QVector<KeyframePick> picks =
                KeyframeParse::parsePickResponse(out, count, 5);
            if (picks.isEmpty()) {
                emit failed(videoPath,
                            QStringLiteral("AI 挑选结果不可解析：%1").arg(out.left(120)));
                return;
            }
            emit finished(videoPath, picks);
        },
        [this, gen, videoPath](const QString &reason) {
            if (gen != m_generation.current())
                return;
            m_reply = nullptr;
            m_busy = false;
            emit failed(videoPath, reason);
        });
    if (!m_reply) { // 请求未发出（图片全部打不开等）
        m_busy = false;
        emit failed(videoPath, QStringLiteral("视觉请求未能发出（候选图片不可读）"));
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
