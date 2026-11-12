#include "subtitletranslator.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QNetworkReply>

namespace {

// 每块条数/并发在途块数（2026-11-12 起按模型档位在 translateAsync 里赋值）：
//   免费档（默认）：45 条/块 + 2 并发——glm-4-flash 输出 token 上限（~4K）内的安全
//     打包值（译文长度 ≈ 原文 1.5~2 倍，45 条 × ~60 token ≈ 2.7K），并发红线实测 1~2；
//   收费档：90 条/块 + 6 并发（云端闸 tierCap 同步放宽）——逼近收费模型上限，
//     输出预算同步放宽到 8K。
constexpr int kChunkFree = 45;
constexpr int kChunkPaid = 90;
constexpr int kParallelFree = 2;
constexpr int kParallelPaid = 6;

// 编号行翻译提示词（与 TextPolisher 同风格：强约束 + 行号一一对应，缺行即降级）
QString buildPrompt(const QVector<Subtitle::Cue> &cues, int start, int count,
                    const QString &targetName)
{
    QString body;
    for (int i = 0; i < count; ++i) {
        QString t = cues.at(start + i).text;
        t.replace(QLatin1Char('\n'), QLatin1Char(' ')); // 保单行，防编号行错位
        body += QStringLiteral("%1. %2\n").arg(i + 1).arg(t);
    }
    return QStringLiteral(
        "你是字幕翻译员。下面是从视频语音识别出的字幕（编号行），请把每一行翻译成%1：\n"
        "规则：\n"
        "1. 逐行输出编号行（\"行号. 译文\"），行号与输入一一对应，顺序不变，不得缺行；\n"
        "2. 只输出译文编号行，禁止解释、注释或重复原文；\n"
        "3. 专有名词、公式、代码保留原文；数字与单位保持原样；\n"
        "4. 译文按字幕风格口语化、简洁；无把握时直译，宁直译不漏行。\n\n"
        "%2").arg(targetName, body);
}

} // namespace

SubtitleTranslator::SubtitleTranslator(QObject *parent)
    : QObject(parent)
{
}

SubtitleTranslator::~SubtitleTranslator()
{
    stop(); // 作废在途请求；回调经 QPointer 守卫，析构后迟到回调安全跳过
}

bool SubtitleTranslator::available()
{
    return !AppSettings::llmApiKey().trimmed().isEmpty();
}

QString SubtitleTranslator::targetLangName(const QString &code)
{
    if (code == QLatin1String("en"))
        return QStringLiteral("English");
    if (code == QLatin1String("ja"))
        return QStringLiteral("日本語");
    if (code == QLatin1String("ko"))
        return QStringLiteral("한국어");
    return QStringLiteral("简体中文");
}

QString SubtitleTranslator::guessSourceLang(const QVector<Subtitle::Cue> &cues)
{
    QString sample;
    for (int i = 0; i < cues.size() && i < 30; ++i)
        sample += cues.at(i).text;
    int cjk = 0, kana = 0, hangul = 0, latin = 0;
    for (const QChar ch : sample) {
        const ushort u = ch.unicode();
        if (u >= 0x3040 && u <= 0x30FF)
            ++kana; // 假名
        else if (u >= 0xAC00 && u <= 0xD7AF)
            ++hangul; // 谚文
        else if (u >= 0x4E00 && u <= 0x9FFF)
            ++cjk; // 汉字
        else if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z'))
            ++latin;
    }
    const int total = sample.size();
    if (total < 40)
        return QString(); // 样本太少不猜，交给翻译通道自行处理
    if (kana * 20 > total) // 假名占比 >5%：日语（日语里的汉字也被假名信号覆盖）
        return QStringLiteral("ja");
    if (hangul * 10 > total) // 谚文 >10%
        return QStringLiteral("ko");
    if (cjk * 10 > total * 3) // 汉字 >30%
        return QStringLiteral("zh");
    if (latin * 2 > total) // 拉丁字母 >50%
        return QStringLiteral("en");
    return QString();
}

void SubtitleTranslator::translateAsync(const QString &path,
                                        const QVector<Subtitle::Cue> &cues,
                                        const QString &targetLang)
{
    stop(); // 管线串行使用；防御性作废上一轮残留
    m_path = path;
    m_cues = cues;
    m_targetName = targetLangName(targetLang);
    // 档位：免费 45 条/块 + 2 并发；收费 90 条/块 + 6 并发（逼近模型上限）
    m_chunk = LlmUtils::cloudTierPaid() ? kChunkPaid : kChunkFree;
    m_parallel = LlmUtils::cloudTierPaid() ? kParallelPaid : kParallelFree;
    m_chunkStarts.clear();
    for (int i = 0; i < cues.size(); i += m_chunk)
        m_chunkStarts.append(i);
    m_translations = QVector<QString>(cues.size());
    m_nextChunk = 0;
    m_inFlight = 0;
    m_chunkDone = 0;
    m_translatedCount = 0;
    m_retryCount = QVector<int>(m_chunkStarts.size(), 0);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_gen.next();

    Logger::instance().info(QStringLiteral("字幕翻译：目标 %1，%2 条字幕 %3 块（并发 %4，%5 档）")
                                .arg(m_targetName)
                                .arg(cues.size())
                                .arg(m_chunkStarts.size())
                                .arg(m_parallel)
                                .arg(LlmUtils::cloudTierPaid()
                                         ? QStringLiteral("收费")
                                         : QStringLiteral("免费")));
    if (m_chunkStarts.isEmpty()) {
        emit finished(path, m_translations, 0);
        return;
    }
    pump();
}

void SubtitleTranslator::stop()
{
    m_gen.invalidate();
    if (m_cancelFlag)
        m_cancelFlag->store(true); // 云端闸里排队的请求出队时静默丢弃
    for (QNetworkReply *r : std::as_const(m_replies))
        LlmUtils::cancelReply(r); // 主动取消 = 静默（两回调都不触发）
    m_replies.clear();
}

void SubtitleTranslator::pump()
{
    // 保持 2 块在途：先派满，之后每块收尾（adopt/gaveUp）补位一次
    while (m_inFlight < m_parallel && m_nextChunk < m_chunkStarts.size()) {
        ++m_inFlight;
        requestChunk(m_nextChunk++);
    }
    if (m_inFlight == 0 && m_nextChunk >= m_chunkStarts.size()) {
        // 先取值再发信号：finished 的接收方可能直接调 stop()（取消路径），成员将被作废
        const QString p = m_path;
        const QVector<QString> t = m_translations;
        const int n = m_translatedCount;
        Logger::instance().info(QStringLiteral("字幕翻译：完成，译文 %1/%2 条")
                                    .arg(n)
                                    .arg(m_translations.size()));
        emit finished(p, t, n);
    }
}

void SubtitleTranslator::requestChunk(int chunkIdx)
{
    const int start = m_chunkStarts.at(chunkIdx);
    const int count = qMin(m_chunk, m_cues.size() - start);

    LlmUtils::ChatParams p;
    p.maxNewTokens = qBound(512, count * 100, LlmUtils::cloudTierPaid() ? 8192 : 4096); // 译文长度 ≈ 原文 1.5 倍，留足预算
    p.temperature = 0.2;
    p.timeoutMs = 180000;
    p.queueIfBusy = true; // 入云端并发闸（免费 Key 并发红线保护）
    p.cancelFlag = m_cancelFlag;
    p.serviceLabel = QStringLiteral("字幕翻译");

    QPointer<SubtitleTranslator> guard(this); // 回调经 QPointer 守卫，析构后安全跳过
    const int gen = m_gen.current();
    QNetworkReply *reply = LlmUtils::postChat(
        buildPrompt(m_cues, start, count, m_targetName), p,
        [guard, gen, chunkIdx, start, count](const QString &out) {
            if (!guard || !guard->m_gen.isValid(gen))
                return;
            // 按行号显式映射（k → 块内第 k 条）：不用 parseNumberedLines 的位置兜底——
            // 翻译里"错位"比"缺行"危害大（缺行=该条单语降级；错位=全文对不上）。
            // 模型合并/漏行时对应条目留空 = 保留原声单语，绝不漂移。
            const QHash<int, QString> lineMap = LlmUtils::parseNumberedLineMap(out);
            QVector<QString> lines(count);
            bool any = false;
            for (auto it = lineMap.cbegin(); it != lineMap.cend(); ++it) {
                if (it.key() >= 1 && it.key() <= count) {
                    lines[it.key() - 1] = it.value();
                    if (!it.value().trimmed().isEmpty())
                        any = true;
                }
            }
            if (!any && guard->m_retryCount.at(chunkIdx) == 0) {
                // 整块解析失败（行号错乱/格式漂移）：纠偏重试一次（重试不占新槽位）
                guard->m_retryCount[chunkIdx] = 1;
                Logger::instance().warn(QStringLiteral("字幕翻译：块 %1 解析全空，重试一次")
                                            .arg(chunkIdx + 1));
                guard->requestChunk(chunkIdx);
                return;
            }
            guard->adoptChunk(chunkIdx, lines);
        },
        [guard, gen, chunkIdx](const QString &reason) {
            if (!guard || !guard->m_gen.isValid(gen))
                return;
            if (guard->m_retryCount.at(chunkIdx) == 0) {
                // 网络失败重试一次（429/超时偶发；重试不占新槽位）
                guard->m_retryCount[chunkIdx] = 1;
                Logger::instance().warn(QStringLiteral("字幕翻译：块 %1 请求失败（%2），重试一次")
                                            .arg(chunkIdx + 1)
                                            .arg(reason));
                guard->requestChunk(chunkIdx);
                return;
            }
            guard->chunkGaveUp(chunkIdx, reason);
        });
    if (reply) {
        m_replies.insert(reply);
        // postChat 在 finished 后 deleteLater 释放，调方只做记账（头文件约定）
        connect(reply, &QObject::destroyed, this, [this, reply] { m_replies.remove(reply); });
    }
    // reply == nullptr = 云端闸满已排队：结果仍经 ok/fail 回调送达，此处无须处理
}

void SubtitleTranslator::adoptChunk(int chunkIdx, const QVector<QString> &lines)
{
    const int start = m_chunkStarts.at(chunkIdx);
    const int count = qMin(m_chunk, m_cues.size() - start);
    for (int i = 0; i < count && i < lines.size(); ++i) {
        const QString t = lines.at(i).trimmed();
        if (!t.isEmpty()) {
            m_translations[start + i] = t;
            ++m_translatedCount;
        }
        // 缺行留空 = 该条保留原声单语（部分采纳语义，绝不漂移）
    }
    finishChunk();
}

void SubtitleTranslator::chunkGaveUp(int chunkIdx, const QString &reason)
{
    const int start = m_chunkStarts.at(chunkIdx);
    const int count = qMin(m_chunk, m_cues.size() - start);
    Logger::instance().warn(QStringLiteral("字幕翻译：块 %1 重试后仍失败，保留原声单语（%2）")
                                .arg(chunkIdx + 1)
                                .arg(reason));
    emit chunkFailed(m_path, start, count, reason);
    finishChunk();
}

void SubtitleTranslator::finishChunk()
{
    --m_inFlight;
    ++m_chunkDone;
    emit chunkProgress(m_path, m_chunkDone, m_chunkStarts.size());
    pump(); // 释放的槽位立即补位
}
