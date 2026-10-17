#include "quizgenerator.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>

namespace {

// 字幕 → 提示词材料（[MM:SS] 行格式；总量截断防超上下文）
QString transcriptFor(const QVector<Subtitle::Cue> &cues, int maxChars)
{
    QString out;
    for (const Subtitle::Cue &c : cues) {
        const QString line = QStringLiteral("[%1] %2\n")
                                 .arg(LlmUtils::formatDuration(c.start / 1000), c.text);
        if (out.size() + line.size() > maxChars)
            break;
        out += line;
    }
    return out;
}

QString buildPrompt(const QVector<Subtitle::Cue> &cues, const QStringList &cardTitles, int count)
{
    QString titles;
    if (!cardTitles.isEmpty())
        titles = QStringLiteral("该视频已有的知识卡片标题（出题侧重参考）：\n%1\n\n")
                     .arg(cardTitles.join(QStringLiteral("、")));
    return QStringLiteral(
               "你是课程自测题出题助手。根据下面的视频字幕（每行带时间）出 %1 道中文自测题，"
               "覆盖视频的核心知识点（概念理解、对比辨析、应用判断），不要出字幕中"
               "没有依据的题。\n"
               "%2"
               "严格只输出一个 JSON 数组（不要解释、不要代码块标记）：\n"
               "[{\"q\":\"题干（可带 [MM:SS] 时间引用）\",\"a\":\"答案（简洁准确，"
               "2~4 句）\"}]\n\n"
               "字幕：\n%3")
               .arg(count)
               .arg(titles, transcriptFor(cues, 12000));
}

} // namespace

// ---- 解析纯函数（供离线自测抽取）----
QVector<QuizItem> QuizParse::parseResponse(const QString &text, int maxCount)
{
    QVector<QuizItem> out;
    const int b = text.indexOf(QLatin1Char('['));
    const int e = text.lastIndexOf(QLatin1Char(']'));
    if (b < 0 || e <= b)
        return out;
    const QJsonArray arr = QJsonDocument::fromJson(text.mid(b, e - b + 1).toUtf8()).array();
    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        QuizItem item;
        item.question = o.value(QStringLiteral("q")).toString().trimmed();
        item.answer = o.value(QStringLiteral("a")).toString().trimmed();
        if (item.question.isEmpty() || item.answer.isEmpty())
            continue;
        // 单行化：题干/答案进 callout 时不能带裸换行破坏 > 前缀结构
        item.question.replace(QLatin1Char('\n'), QLatin1Char(' '));
        item.answer.replace(QLatin1Char('\n'), QLatin1Char(' '));
        out << item;
        if (out.size() >= maxCount)
            break;
    }
    return out;
}

QuizGenerator::QuizGenerator(QObject *parent)
    : QObject(parent)
{
}

QuizGenerator::~QuizGenerator()
{
    stop();
}

bool QuizGenerator::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void QuizGenerator::generateAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                                  const QStringList &cardTitles, int count)
{
    stop();
    if (cues.isEmpty()) {
        emit failed(videoPath, QStringLiteral("还没有字幕，无法出题"));
        return;
    }
    m_busy = true;
    const int gen = m_generation.next();
    const int n = qBound(3, count, 15);

    emit stateChanged(QStringLiteral("AI 正在出 %1 道自测题…").arg(n));
    LlmUtils::ChatParams params;
    params.maxNewTokens = 300 * n + 200;
    params.temperature = 0.4;
    // 流式（默认）：15 题满额 maxNewTokens≈4700，非流式下传输超时=总超时，
    // 长生成会被 180s 误杀（llmutils.h 记档的实测坑）；流式只判停滞
    params.timeoutMs = 180000;

    m_reply = LlmUtils::postChat(
        buildPrompt(cues, cardTitles, n), params,
        [this, gen, videoPath, n](const QString &out) {
            if (gen != m_generation.current())
                return;
            m_reply = nullptr;
            m_busy = false;
            const QVector<QuizItem> items = QuizParse::parseResponse(out, n);
            if (items.size() < 3) { // 少于 3 题视为解析失败/模型敷衍
                emit failed(videoPath,
                            QStringLiteral("自测题结果不完整（仅 %1 题）：%2")
                                .arg(items.size())
                                .arg(out.left(120)));
                return;
            }
            emit finished(videoPath, items);
        },
        [this, gen, videoPath](const QString &reason) {
            if (gen != m_generation.current())
                return;
            m_reply = nullptr;
            m_busy = false;
            emit failed(videoPath, reason);
        });
    if (!m_reply) {
        m_busy = false;
        emit failed(videoPath, QStringLiteral("请求未能发出"));
    }
}

void QuizGenerator::stop()
{
    m_generation.invalidate();
    if (m_reply) {
        LlmUtils::cancelReply(m_reply);
        m_reply = nullptr;
    }
    m_busy = false;
}
