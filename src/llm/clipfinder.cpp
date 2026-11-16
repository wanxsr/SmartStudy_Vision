#include "clipfinder.h"

#include "llmutils.h"
#include "settingsdialog.h"

#include <QHash>
#include <QNetworkReply>
#include <QRegularExpression>
#include <cstdio>
#include <algorithm>

// ===== AiClipFinder 实现 =====
// 把整片字幕编号后交给云端大模型（默认 GLM-4-Flash-250414），让它输出"行号. 断点标签"
// （第一题 / 栈的定义 / 递归三要素 …），再把行号映射回对应字幕起始时间。
// 字幕长时按字数预算分段串行请求（每段仍用整片全局行号，便于统一换算）。

namespace {

constexpr int kChunkChars = 6000;      // 单段提示词里字幕正文的字数预算
constexpr int kMinTarget = 4;          // 目标断点数的下/上限（按全片时长推算）
constexpr int kMaxTarget = 24;
constexpr int kMinPerChunk = 2;        // 单段至少要求的断点数
constexpr qint64 kNearDuplicateMs = 18000; // 跨段合并：18s 内视为同一处断点

// 毫秒 → 提示词时间戳（格式实现收敛在 LlmUtils::formatDuration，供总结/断点共用）
QString hms(qint64 ms)
{
    return LlmUtils::formatDuration(qMax<qint64>(0, ms / 1000));
}

// 清掉模型爱加的前后缀：实测 glm-4-flash 在命名任务里会输出「标签：线性表区别」，
// 这类前缀进了断点表就变成噪声标签（"标签："两个字占位还看不出内容）。
QString cleanLabel(const QString &raw)
{
    QString s = raw.trimmed();
    static const QRegularExpression prefix(
        QStringLiteral("^(?:标签|断点|名称|主题)\\s*[：:、.]\\s*"));
    s.remove(prefix);
    // 去掉整体包裹的引号/书名号
    static const QRegularExpression wrap(
        QStringLiteral("^[「『\"'《]\\s*(.+?)\\s*[」』\"'》]$"));
    const QRegularExpressionMatch m = wrap.match(s);
    if (m.hasMatch())
        s = m.captured(1).trimmed();
    return s;
}

// 模型有时会把「自己的列表序号」和「字幕行号」一起写出来：`3. 9. 第二题`。
// 解析器按第一个数字取键，会把行号 9 的断点错落到第 3 行（实测 glm-4-flash 会这样），
// 断点时间因此整片错位。这里识别这种双层编号并取内层那个（真正的字幕行号）。
// 返回 true 表示发生了纠正。
bool unwrapDoubledIndex(int *key, QString *label)
{
    static const QRegularExpression inner(
        QStringLiteral("^\\s*(\\d+)\\s*[.、:：)）]\\s*(\\S.*)$"));
    const QRegularExpressionMatch m = inner.match(*label);
    if (!m.hasMatch())
        return false;
    const int innerIdx = m.captured(1).toInt();
    if (innerIdx < 1)
        return false;
    *key = innerIdx;
    *label = m.captured(2).trimmed();
    return true;
}

// 目标断点数：约每 3 分钟一个，夹在 [kMinTarget, kMaxTarget]（断点是路标，不是字幕）
int targetCount(qint64 durationMs)
{
    const qint64 minutes = durationMs > 0 ? durationMs / 60000 : 0;
    const int byDuration = static_cast<int>(minutes / 3) + 1;
    return qBound(kMinTarget, byDuration, kMaxTarget);
}

// 自动断点提示词：本段字幕用整片全局行号编号，模型只回"行号. 标签"
QString buildFindPrompt(const QVector<Subtitle::Cue> &cues, int base, int count,
                        const QString &guidance, int maxOut)
{
    QString p = QStringLiteral(
        "你是课堂视频断点助手。下面是按时间排列的视频字幕（每行开头是行号）。"
        "请找出每一个「题目 / 知识点 / 章节」的起始行，作为可跳转的断点。\n"
        "规则：\n"
        "1. 每行只写「行号. 标签」，行号就是下面字幕里那个编号；"
        "不要另加自己的序号，也不要把行号写进标签里。正确示例：9. 栈和队列\n"
        "2. 只输出断点所在的行，其余行不要出现在输出里，更不要逐行回答「无」；\n"
        "3. 标签短而准确，能一眼看出这个断点是什么（如「第一题」「栈的定义」「递归三要素」），"
        "整行不超过 20 字，直接写内容本身，不要加「标签：」这类前缀或括号注释；\n"
        "4. 同一题/同一知识点只标起始行一次，不要拆碎；\n"
        "5. 断点是复习路标而非逐句标注：本段最多输出 %1 个，宁少勿滥；\n"
        "6. 禁止解释、复述句子；确实没有明显断点就只输出一行：无\n\n")
                    .arg(maxOut);
    if (!guidance.trimmed().isEmpty())
        p += QStringLiteral("用户特别关注的内容：%1\n只在与这些内容相关的段落起始处标断点。\n\n")
                 .arg(guidance.trimmed());
    p += QStringLiteral("字幕：\n");
    for (int i = 0; i < count; ++i) {
        const int idx = base + i;
        p += QStringLiteral("%1. [%2] %3\n")
                 .arg(idx + 1)
                 .arg(hms(cues.at(idx).start), cues.at(idx).text);
    }
    return p;
}

// 命名提示词：给每个断点位置配上前 2 句 / 后 2 句上下文
QString buildLabelPrompt(const QVector<Subtitle::Cue> &cues,
                         const QVector<int> &indices)
{
    QString p = QStringLiteral(
        "你是课堂视频断点助手。下面是若干断点位置及其上下文（每处给出该处字幕与前后各两句）。\n"
        "请给每处断点起一个短标签，能一眼看出这一段在讲什么（如「栈的定义」「递归三要素」「第一题」）。\n"
        "规则：\n"
        "1. 每行格式固定为：序号. 标签；\n"
        "2. 标签不超过 20 字，直接写内容本身，不要复述整句、不要加解释或括号注释，"
        "也不要写「标签：」这类前缀；\n"
        "3. 序号必须与下面给出的一致，一处一行。\n\n");
    for (int i = 0; i < indices.size(); ++i) {
        const int at = indices.at(i);
        QString ctx;
        for (int j = qMax(0, at - 2); j <= qMin(cues.size() - 1, at + 2); ++j) {
            if (j == at)
                ctx += QStringLiteral("【%1】").arg(cues.at(j).text);
            else
                ctx += cues.at(j).text;
            ctx += QLatin1Char(' ');
        }
        p += QStringLiteral("%1. [%2] %3\n").arg(i + 1).arg(hms(cues.at(at).start), ctx.trimmed());
    }
    return p;
}

// 把断点列表按时间抽稀到 maxCount 个（均匀取样，保证覆盖全片）
QVector<QPair<qint64, QString>> thinTo(const QVector<QPair<qint64, QString>> &list, int maxCount)
{
    if (maxCount <= 0 || list.size() <= maxCount)
        return list;
    const int n = list.size();
    QVector<QPair<qint64, QString>> out;
    out.reserve(maxCount);
    for (int i = 0; i < maxCount; ++i) {
        const int idx = (maxCount == 1) ? 0 : (i * (n - 1)) / (maxCount - 1);
        out << list.at(idx);
    }
    return out;
}

} // namespace

AiClipFinder::AiClipFinder(QObject *parent)
    : QObject(parent)
{
}

AiClipFinder::~AiClipFinder()
{
    stop();
}

bool AiClipFinder::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void AiClipFinder::stop()
{
    m_generation.invalidate();
    m_busy = false;
    m_path.clear();
    m_guidance.clear();
    m_cues.clear();
    m_chunks.clear();
    m_found.clear();
    m_chunkIndex = 0;
    if (m_queueCancel)
        m_queueCancel->store(true); // 撤回还在云端闸里排队的请求（不真实发出）
    if (m_reply) {
        QNetworkReply *r = m_reply;
        m_reply = nullptr;
        LlmUtils::cancelReply(r);
    }
}

// 一次在线调用：请求构造与响应/错误解析在 LlmUtils::postChat（供各云端功能共用），
// 本层只负责代次守卫（stop() 后迟到的结果一律丢弃）与在途请求登记（供 stop 中止）。
void AiClipFinder::findAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                             const QString &guidance, qint64 durationMs)
{
    if (videoPath.isEmpty() || cues.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有断点识别在进行"));
        return;
    }
    if (!available()) {
        emit failed(videoPath,
                    QStringLiteral("未配置在线 API Key：请在「设置 → 在线 API」粘贴 Key"));
        return;
    }
    m_busy = true;
    m_generation.invalidate(); // 作废上一次的迟到结果
    m_reply = nullptr;
    m_queueCancel = std::make_shared<std::atomic<bool>>(false); // 本轮排队请求的取消句柄
    m_path = videoPath;
    m_guidance = guidance;
    m_cues = cues;
    m_found.clear();
    m_target = targetCount(durationMs);

    // 按字数预算分段：每段仍用整片全局行号编号，行号→时间的换算无需分段偏移
    m_chunks.clear();
    int base = 0;
    int chars = 0;
    for (int i = 0; i < cues.size(); ++i) {
        const int len = cues.at(i).text.size() + 12; // 行号/时间戳的固定开销
        if (i > base && chars + len > kChunkChars) {
            m_chunks << qMakePair(base, i - base);
            base = i;
            chars = 0;
        }
        chars += len;
    }
    m_chunks << qMakePair(base, cues.size() - base);
    requestChunk(0);
}

void AiClipFinder::requestChunk(int index)
{
    if (index >= m_chunks.size()) {
        finishChunks();
        return;
    }
    m_chunkIndex = index;
    const int base = m_chunks.at(index).first;
    const int count = m_chunks.at(index).second;
    // 本段分到的配额：按本段字幕占全片的比例摊目标数，至少 2 个（否则短段会一个都不标）
    const int total = qMax(1, static_cast<int>(m_cues.size()));
    const int share = qMax(kMinPerChunk, m_target * count / total);
    emit stateChanged(m_chunks.size() > 1
                          ? QStringLiteral("AI 自动标签… 第 %1/%2 段")
                                .arg(index + 1).arg(m_chunks.size())
                          : QStringLiteral("AI 自动标签…"));

    const int gen = m_generation.current();
    LlmUtils::ChatParams params;
    params.maxNewTokens = 2048;
    params.temperature = 0.2;
    // 云端并发闸：与总结/卡片/导图并跑时排队而非连环 429；stop 可撤回排队请求
    params.queueIfBusy = true;
    params.cancelFlag = m_queueCancel;

    QNetworkReply *reply = LlmUtils::postChat(
        buildFindPrompt(m_cues, base, count, m_guidance, share), params,
        [this, gen, index](const QString &text) {
            if (gen != m_generation.current())
                return; // 已被 stop() 作废
            parseBoundaries(m_cues, text, &m_found);
            requestChunk(index + 1);
        },
        [this, gen](const QString &reason) {
            if (gen != m_generation.current())
                return;
            m_busy = false;
            m_chunks.clear();
            emit failed(m_path, reason);
        });
    m_reply = reply;
    // reply 由 LlmUtils 在 finished 后 deleteLater；销毁时摘除（判等防误清下一个请求）
    connect(reply, &QObject::destroyed, this, [this, reply]() {
        if (m_reply == reply)
            m_reply = nullptr;
    });
}

// 各段结果合并：去近邻（跨段边界处可能被两段各标一次）→ 按目标数抽稀 → 上报
void AiClipFinder::finishChunks()
{
    m_busy = false;
    QVector<QPair<qint64, QString>> list = m_found;
    std::sort(list.begin(), list.end(),
              [](const QPair<qint64, QString> &a, const QPair<qint64, QString> &b) {
                  return a.first < b.first;
              });
    QVector<QPair<qint64, QString>> merged;
    for (const auto &b : list) {
        if (!merged.isEmpty() && b.first - merged.constLast().first < kNearDuplicateMs)
            continue; // 同一处的重复标注
        merged << b;
    }
    merged = thinTo(merged, m_target);
    const QString path = m_path;
    m_chunks.clear();
    m_found.clear();
    if (merged.isEmpty()) {
        emit failed(path, QStringLiteral("AI 未识别到明显断点"));
        return;
    }
    emit finished(path, merged);
}

void AiClipFinder::labelAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                              const QVector<qint64> &positions)
{
    if (videoPath.isEmpty() || cues.isEmpty() || positions.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有断点识别在进行"));
        return;
    }
    if (!available()) {
        emit failed(videoPath,
                    QStringLiteral("未配置在线 API Key：请在「设置 → 在线 API」粘贴 Key"));
        return;
    }
    // 位置来自字幕起始时间，按时间精确对回下标
    QVector<int> indices;
    for (qint64 pos : positions) {
        for (int i = 0; i < cues.size(); ++i) {
            if (cues.at(i).start == pos) {
                indices << i;
                break;
            }
        }
    }
    if (indices.isEmpty()) {
        // 正常不可达（断点起点恒取 cue.start）；一旦发生必须发信号，否则
        // 调用方（断点检测任务）收不到 finished/failed，会停在执行中不动
        emit failed(videoPath, QStringLiteral("断点位置对不上字幕时间轴"));
        return;
    }

    m_busy = true;
    m_generation.invalidate();
    m_reply = nullptr;
    m_queueCancel = std::make_shared<std::atomic<bool>>(false); // 本轮排队请求的取消句柄
    m_path = videoPath;
    m_cues = cues;
    emit stateChanged(QStringLiteral("本地检测到 %1 个断点，正在让 AI 起名…").arg(indices.size()));

    const int gen = m_generation.current();
    LlmUtils::ChatParams params;
    params.maxNewTokens = 2048;
    params.temperature = 0.2;
    params.queueIfBusy = true; // 云端并发闸；stop 可撤回排队请求
    params.cancelFlag = m_queueCancel;

    QNetworkReply *reply = LlmUtils::postChat(
        buildLabelPrompt(cues, indices), params,
        [this, gen, indices](const QString &text) {
            if (gen != m_generation.current())
                return;
            m_busy = false;
            const QHash<int, QString> map = LlmUtils::parseNumberedLineMap(text);
            QVector<QPair<qint64, QString>> labeled;
            for (int i = 0; i < indices.size(); ++i) {
                const QString label = cleanLabel(map.value(i + 1));
                if (label.isEmpty() || label == QStringLiteral("无"))
                    continue;
                labeled << qMakePair(m_cues.at(indices.at(i)).start, label);
            }
            const QString path = m_path;
            if (labeled.isEmpty()) {
                emit failed(path, QStringLiteral("AI 未给出可用标签"));
                return;
            }
            emit finished(path, labeled);
        },
        [this, gen](const QString &reason) {
            if (gen != m_generation.current())
                return;
            m_busy = false;
            emit failed(m_path, reason);
        });
    m_reply = reply;
    connect(reply, &QObject::destroyed, this, [this, reply]() {
        if (m_reply == reply)
            m_reply = nullptr;
    });
}

void AiClipFinder::parseBoundaries(const QVector<Subtitle::Cue> &cues, const QString &text,
                                   QVector<QPair<qint64, QString>> *out) const
{
    if (qEnvironmentVariableIsSet("SSV_CLIP_DEBUG_RAW")) {
        std::fputs("---- RAW ----\n", stderr);
        std::fputs(text.toUtf8().constData(), stderr);
        std::fputs("\n---- /RAW ----\n", stderr);
    }
    const QHash<int, QString> map = LlmUtils::parseNumberedLineMap(text);
    QList<int> keys = map.keys();
    std::sort(keys.begin(), keys.end());
    for (int k : keys) {
        QString label = map.value(k);
        unwrapDoubledIndex(&k, &label); // 模型多写了一层序号时取真正的字幕行号
        if (k < 1 || k > cues.size())
            continue;
        label = cleanLabel(label);
        if (label.isEmpty() || label == QStringLiteral("无") || label == QStringLiteral("没有"))
            continue;
        out->append(qMakePair(cues.at(k - 1).start, label));
    }
}
