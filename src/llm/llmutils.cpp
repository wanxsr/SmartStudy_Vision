#include "llmutils.h"

#include "devroot.h"
#include "settingsdialog.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QUrl>

#include <functional>
#include <memory>

namespace LlmUtils {

namespace {
// tools/sherpa 的候选目录（SenseVoice 模型与 sherpa-onnx 运行时）
QList<QDir> sherpaDirs()
{
    QList<QDir> dirs;
    const QString app = QCoreApplication::applicationDirPath();
    auto add = [&dirs](const QString &p) {
        const QDir d(p);
        if (d.exists())
            dirs << d;
    };
    add(QDir(app).absoluteFilePath(QStringLiteral("../../tools/sherpa")));
    add(QDir(app).absoluteFilePath(QStringLiteral("../tools/sherpa")));
    add(QDir(app).absoluteFilePath(QStringLiteral("tools/sherpa")));
    add(QStringLiteral("tools/sherpa"));
    // 兜底：源码树（编译期注入，见 devroot.h）——exe 误落任何构建目录也能找到
    const QString dev = DevRoot::candidate(QStringLiteral("tools/sherpa"));
    if (!dev.isEmpty())
        dirs << QDir(dev);
    return dirs;
}

// 默认在线服务：智谱开放平台 GLM-4-Flash-250414（免费），OpenAI 兼容 chat/completions 端点。
// 2026-10-19 起从 GLM-4.7-Flash 改回：4.7-flash 是"混合思考"模型，逐行/结构化输出
// 易被 reasoning token 挤占预算（实测 content 为空）且高峰 429 频繁；
// 250414 是稳定的非推理快照。用户可在设置里改成任何 OpenAI 兼容模型名。
constexpr const char *kDefaultApiBase =
    "https://open.bigmodel.cn/api/paas/v4/chat/completions";
constexpr const char *kDefaultApiModel = "glm-4-flash-250414";

// 共用的在线访问管理器（懒建；单例复用连接。须在 GUI 线程首次调用）
QNetworkAccessManager *sharedNam()
{
    static QNetworkAccessManager *nam = nullptr;
    if (!nam)
        nam = new QNetworkAccessManager(qApp);
    return nam;
}

// ---- 云端并发闸（2026-10-16；2026-11-12 改档位联动）----
// 免费档并发红线实测只有 1~2（2026-10-19，glm-4-flash-250414：2 路勉强、3 路必 1302
// "账户已达到速率限制"）。2026-11-12 起闸值按模型档位（QSettings llm/apiTier）联动：
// free=2 不变；paid=6 放宽以逼近收费模型上限（配合校对/翻译分层的档位并发）。
// queueIfBusy=true 的云端请求共用这道闸：在途 <上限 直发，超出排队等槽位。
// 本地 llama-server（localhost）不受限——不占云端配额、自有队列。仅 GUI 线程
//（postChat 契约），无需加锁。
int s_cloudInFlight = 0;
// 模型档位 → 并发上限（免费 2 / 收费 6，见 LlmUtils::cloudTierPaid 注释）
int tierCap()
{
    QSettings s;
    const QString tier = s.value(QStringLiteral("llm/apiTier"), QStringLiteral("free"))
                             .toString();
    return tier.compare(QStringLiteral("paid"), Qt::CaseInsensitive) == 0 ? 6 : 2;
}
// 排队条目：starter 连同取消句柄一起保存——出队时句柄已置位（生成器 stop()）则
// 静默丢弃，不再真实发出请求（此前排队请求取消不生效，照发白烧免费 Key 配额）
struct QueuedCloudRequest
{
    std::function<QNetworkReply *()> starter;
    std::shared_ptr<std::atomic<bool>> cancelFlag; // 可为空 = 不可取消
};
QVector<QueuedCloudRequest> s_cloudQueue;

bool isLocalEndpoint(const QString &url)
{
    const QString host = QUrl(url).host();
    return host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost")
           || host == QLatin1String("::1");
}

void cloudSlotReleased()
{
    --s_cloudInFlight;
    // FIFO 放行排队请求；已取消的条目直接丢弃（不占槽位、两回调都不触发）；
    // 迟到的 reply 由自身 finished/destroyed 归还槽位
    while (s_cloudInFlight < tierCap() && !s_cloudQueue.isEmpty()) {
        const QueuedCloudRequest item = s_cloudQueue.takeFirst();
        if (item.cancelFlag && item.cancelFlag->load())
            continue;
        ++s_cloudInFlight;
        item.starter();
    }
}

// 发一次 chat/completions 并接好响应处理；body 为已构造完整的请求体。
// 端点/鉴权/服务名取自 params（云端在线 API 与本地 llama-server 共用本实现）。
// SSE 增量读取：自己累积原始字节（readyRead 消费过的数据 finished 时 readAll 拿不到），
// 帧可能被 readyRead 从中间截断，故按空行切分、残段留到下次；
// 一帧 SSE 都没见到（代理忽略 stream 返回普通 JSON）则走 finished 的整包解析兜底。
QNetworkReply *postChatImpl(const QJsonObject &body, const ChatParams &params,
                            const std::function<void(const QString &)> &ok,
                            const std::function<void(const QString &)> &fail,
                            const std::function<void(const QString &)> &onDelta)
{
    const QString service = params.serviceLabel.isEmpty() ? QStringLiteral("在线 API")
                                                          : params.serviceLabel;
    const QString url = params.endpoint.isEmpty() ? onlineChatEndpoint() : params.endpoint;
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const QString key = params.apiKey.isEmpty() ? AppSettings::llmApiKey() : params.apiKey;
    if (!key.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + key.toUtf8());
    req.setTransferTimeout(params.timeoutMs);

    // 创建 reply 并接好响应解析（并发闸排队时，此 lambda 由调度器在槽位空闲时调用）
    const auto starter = [body, req, params, ok, fail, onDelta,
                          service]() -> QNetworkReply * {
        QNetworkReply *reply =
            sharedNam()->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));

        // 槽位归还（幂等：finished 与 destroyed 都可能先行触发，只还一次）
        auto released = std::make_shared<bool>(false);
        const auto releaseSlot = [released]() {
            if (*released)
                return;
            *released = true;
            cloudSlotReleased();
        };
        QObject::connect(reply, &QNetworkReply::finished, reply, releaseSlot,
                         Qt::QueuedConnection);
        QObject::connect(reply, &QObject::destroyed, releaseSlot);

        auto raw = std::make_shared<QByteArray>();   // 全部原始字节（兜底解析要用完整包）
        auto parsed = std::make_shared<int>(0);      // 已切帧消费到的位置
        auto sawSse = std::make_shared<bool>(false);
        auto text = std::make_shared<QString>();
        auto streamErr = std::make_shared<QString>();
        // usage token 经 SSE 帧/整包 JSON 两路回填（出参由调用方持有，ok 前写入完毕）
        const auto usageP = std::make_shared<qint64>(-1);
        const auto usageC = std::make_shared<qint64>(-1);

        // 处理一帧：取出增量累加、记录错误、判断是否 SSE
        const auto eatFrame = [sawSse, text, streamErr, onDelta, usageP, usageC](const QByteArray &frame) {
            QString delta;
            QString err;
            bool done = false;
            if (!parseSseFrame(frame, &delta, &done, &err, usageP.get(), usageC.get()))
                return; // 非 SSE 帧（如兜底的整包 JSON 被切成多段）
            *sawSse = true;
            if (!err.isEmpty()) {
                *streamErr = err;
                return;
            }
            if (delta.isEmpty())
                return; // 首帧只有 role、末帧 content 为空串
            *text += delta;
            if (onDelta)
                onDelta(*text); // 送累积全文，消费端无需自己拼接
        };

        QObject::connect(reply, &QIODevice::readyRead, reply,
                         [reply, raw, parsed, eatFrame]() {
                             raw->append(reply->readAll());
                             drainSseFrames(*raw, parsed.get(), eatFrame);
                         });

        QObject::connect(
            reply, &QNetworkReply::finished, reply,
            [reply, raw, parsed, eatFrame, sawSse, text, streamErr, service, params, ok, fail,
             usageP, usageC]() {
                reply->deleteLater();
                if (reply->property("zhi_cancelled").toBool())
                    return; // 经 cancelReply() 的主动取消：契约=两回调都不触发（消费端已自行收尾）
                if (reply->error() == QNetworkReply::OperationCanceledError) {
                    // 未打取消标记的 OperationCanceled = setTransferTimeout 的传输超时。
                    // 此前与主动取消混为一谈被静默吞掉：消费端 busy 永久卡死、成员 reply
                    // 悬垂（qaagent stop/析构对已释放对象 abort → UAF）——2026-10-13 实审修复
                    fail(QStringLiteral("%1 请求超时（%2 秒无响应），已放弃。可重试或检查网络/代理。")
                             .arg(service)
                             .arg(params.timeoutMs / 1000));
                    return;
                }

                // 末尾可能还剩一帧没被空行收尾
                if (*parsed < raw->size()) {
                    const QByteArray tail = raw->mid(*parsed);
                    *parsed = raw->size();
                    eatFrame(tail);
                }

                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

                if (*sawSse) {
                    if (!streamErr->isEmpty()) {
                        fail(QStringLiteral("%1：%2").arg(service, *streamErr));
                        return;
                    }
                    if (reply->error() != QNetworkReply::NoError) {
                        fail(QStringLiteral("网络错误（流式中断）：%1").arg(reply->errorString()));
                        return;
                    }
                    // usage 出参回填（ok 前完成；无 usage 的服务保持 -1 哨兵不写）
                    if (params.usagePromptTokens && *usageP >= 0)
                        *params.usagePromptTokens = *usageP;
                    if (params.usageCompletionTokens && *usageC >= 0)
                        *params.usageCompletionTokens = *usageC;
                    const QString out = text->trimmed();
                    if (out.isEmpty() && !params.emptyIsOk)
                        fail(QStringLiteral("%1 返回为空").arg(service));
                    else
                        ok(out);
                    return;
                }

                // ---- 兜底：非 SSE 响应，按整包 JSON 解析 ----
                const QByteArray data = *raw;
                // OpenAI 兼容错误体：{"error":{"message":"…"}}
                const QString errMsg = QJsonDocument::fromJson(data)
                                           .object()
                                           .value(QStringLiteral("error"))
                                           .toObject()
                                           .value(QStringLiteral("message"))
                                           .toString();

                if (reply->error() != QNetworkReply::NoError) {
                    fail(status > 0
                             ? QStringLiteral("%1 HTTP %2：%3")
                                   .arg(service).arg(status)
                                   .arg(errMsg.isEmpty() ? reply->errorString() : errMsg)
                             : QStringLiteral("网络错误：%1").arg(reply->errorString()));
                    return;
                }
                if (status != 200) {
                    fail(QStringLiteral("%1 HTTP %2：%3")
                             .arg(service).arg(status)
                             .arg(errMsg.isEmpty() ? QStringLiteral("服务异常") : errMsg));
                    return;
                }

                const QJsonObject whole = QJsonDocument::fromJson(data).object();
                const QString out = whole
                                        .value(QStringLiteral("choices"))
                                        .toArray()
                                        .at(0)
                                        .toObject()
                                        .value(QStringLiteral("message"))
                                        .toObject()
                                        .value(QStringLiteral("content"))
                                        .toString()
                                        .trimmed();
                // usage 出参回填（整包 JSON 的 usage 字段）
                if (params.usagePromptTokens || params.usageCompletionTokens) {
                    const QJsonObject us = whole.value(QStringLiteral("usage")).toObject();
                    if (!us.isEmpty()) {
                        if (params.usagePromptTokens)
                            *params.usagePromptTokens =
                                us.value(QStringLiteral("prompt_tokens")).toVariant().toLongLong();
                        if (params.usageCompletionTokens)
                            *params.usageCompletionTokens =
                                us.value(QStringLiteral("completion_tokens"))
                                    .toVariant()
                                    .toLongLong();
                    }
                }
                if (out.isEmpty() && !params.emptyIsOk)
                    fail(QStringLiteral("%1 返回为空").arg(service));
                else
                    ok(out);
            });
        return reply;
    };

    // ---- 并发闸调度：本地直发；闸内直发；闸满且允许排队 → FIFO，返回空 reply ----
    if (!params.queueIfBusy || isLocalEndpoint(url))
        return starter();
    if (s_cloudInFlight < tierCap()) {
        ++s_cloudInFlight;
        return starter();
    }
    s_cloudQueue.append({starter, params.cancelFlag});
    return nullptr; // 排队中：契约见 ChatParams::queueIfBusy（结果照常走 ok/fail 回调）
}
} // namespace

// 主动取消：打标记再 abort——finished 据标记区分"用户取消"（静默）与"传输超时"（走 fail）
void cancelReply(QNetworkReply *reply)
{
    if (!reply)
        return;
    reply->setProperty("zhi_cancelled", true);
    reply->abort();
}

namespace {

// base → 完整 chat/completions 端点（空=智谱默认）。文本与视觉端点共用同一补全规则
QString completeChatEndpoint(const QString &base)
{
    QString ep = base;
    if (ep.isEmpty())
        ep = QString::fromLatin1(kDefaultApiBase);
    if (!ep.contains(QStringLiteral("chat/completions"))) {
        if (ep.endsWith(QLatin1Char('/')))
            ep += QStringLiteral("chat/completions");
        else
            ep += QStringLiteral("/chat/completions");
    }
    return ep;
}

} // namespace

QString onlineChatEndpoint()
{
    return completeChatEndpoint(AppSettings::llmApiBase());
}

QString onlineChatModel()
{
    const QString m = AppSettings::llmApiModel();
    return m.isEmpty() ? QString::fromLatin1(kDefaultApiModel) : m;
}

QString visionChatEndpoint()
{
    // 视觉端点独立配置（llm/visionApiBase），空=跟随主 API 地址
    return completeChatEndpoint(AppSettings::visionApiBase());
}

QString visionApiKey()
{
    // 视觉 Key 独立配置（llm/visionApiKey），空=跟随主 Key
    const QString k = AppSettings::visionApiKey();
    return k.isEmpty() ? AppSettings::llmApiKey() : k;
}

QString linkifyPageRefs(const QString &escapedHtml, const QStringList &docPaths)
{
    static const QRegularExpression re(QStringLiteral("\\[页\\s*(\\d{1,4})\\]"));
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(escapedHtml);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        out += escapedHtml.mid(last, m.capturedStart() - last);
        const int page = m.captured(1).toInt();
        // 候选文档表整体编码进 path（'/' 也转义），点击端 url.path() 解码还原；
        // 多份 PDF 用 '|' 分隔供消歧，单份即直接指路
        const QString docList = docPaths.join(QStringLiteral("|"));
        const QString enc = QString::fromUtf8(docList.toUtf8().toPercentEncoding());
        out += QStringLiteral("<a href=\"pdfpage://p/%1?n=%2\" style=\"color:#4A90D9;\">%3</a>")
                   .arg(enc, QString::number(page), m.captured(0));
        last = m.capturedEnd();
    }
    out += escapedHtml.mid(last);
    return out;
}

QString formatDuration(qint64 totalSeconds)
{
    const qint64 h = totalSeconds / 3600, m = (totalSeconds % 3600) / 60, s = totalSeconds % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2")
        .arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

QStringList availableOnnxModels()
{
    QStringList out;
    for (const QDir &d : sherpaDirs()) {
        QDirIterator it(d.absolutePath(), QStringList{QStringLiteral("*.onnx")}, QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext())
            out << it.next();
    }
    out.removeDuplicates();
    return out;
}

QString stripAnsi(const QString &s)
{
    static const QRegularExpression ansiRe(QStringLiteral("\\x1b\\[[0-9;]*m"));
    QString t = s;
    t.remove(ansiRe);
    return t;
}

QHash<int, QString> parseNumberedLineMap(const QString &out)
{
    static const QRegularExpression re(QStringLiteral("^\\s*(\\d+)\\s*[.、:：)）]\\s*(.+)$"));
    QHash<int, QString> map;
    const QStringList lines = out.split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = stripAnsi(raw);
        const QRegularExpressionMatch m = re.match(line.trimmed());
        if (!m.hasMatch())
            continue;
        bool ok = false;
        const int idx = m.captured(1).toInt(&ok);
        if (ok && idx >= 1)
            map[idx] = m.captured(2).trimmed();
    }
    return map;
}

// 合并行恢复：小模型会把短行并进上一条物理行（实测甚至整块 30 行连成一个无换行的
// 长行："…交点就是2. 质心3. 其实…"），行首锚定解析缺行 → 整批拒绝，校对从此全块
// 失效。按期望行号顺序在全文中定位 "k<分隔符>" 标记切分：相邻标记之间的文本即该行
// 内容（首标记前的 banner/噪声丢弃）。
// 候选优先级：数字前不带数字的候选优先（"12." 不得先于真 "2."）；行内数字串与行号
// 同数字邻接的候选（"…1234567"+"7."→"77."，此时唯一的 7 候选前邻数字）兜底。
// 回溯要求 1..expected 链条完整闭合，否则返回空（调用方整批保留原文）；切错位置的
// 残留行由上层编辑距离护栏逐行拒绝（保留该行原文），不会毒化整批。
// 注意须在 parseNumberedLines 之前定义：自测 harness 按函数序抽取为单文件。
QVector<QString> splitMergedNumberedLines(const QString &text, int expected)
{
    if (expected <= 0)
        return {};
    const QRegularExpression sep(QStringLiteral("[.、:：)）]"));
    // 行号 k 的全部候选标记位置：数字 k 后紧跟分隔符；无数字前缀的排在前
    const auto candidatesOf = [&text, &sep](int k, int from) {
        const QString numStr = QString::number(k);
        QVector<int> plain;
        QVector<int> digitPrev;
        int searchFrom = from;
        while (searchFrom >= 0) {
            const int idx = text.indexOf(numStr, searchFrom);
            if (idx < 0)
                break;
            searchFrom = idx + 1;
            const int after = idx + numStr.size();
            if (after >= text.size() || !sep.match(text.mid(after, 1)).hasMatch())
                continue;
            (idx > 0 && text.at(idx - 1).isDigit() ? digitPrev : plain) << idx;
        }
        return plain + digitPrev;
    };
    QVector<QString> result(expected);
    // 回溯放置 k..expected：某一步选错（行内伪标记）会导致后续行号找不到，回溯换候选
    const std::function<bool(int, int)> place = [&](int k, int from) -> bool {
        if (k > expected) {
            result[expected - 1] = text.mid(from).trimmed();
            return true;
        }
        const QVector<int> cands = candidatesOf(k, from);
        for (const int idx : cands) {
            if (k > 1)
                result[k - 2] = text.mid(from, idx - from).trimmed();
            if (place(k + 1, idx + QString::number(k).size() + 1))
                return true;
        }
        return false;
    };
    if (!place(1, 0))
        return {};
    return result;
}

QVector<QString> parseNumberedLines(const QString &out, int expected)
{
    // 部分采纳语义（2026-10-16）：1.5B 模型对长块有三种合规失败——合并行（恢复解析
    // 可修）、截断（max_tokens 兜底）、**主动省略行**（实测 30 行块跳过 10 行"冗余"
    // 内容，显式禁令也拦不住）。全有全无会让整块校对白跑，改为：找到的行照常返回、
    // 缺失行留空串（TextPolisher 对空串按"不改"处理，该行保留原文——逐行仍有编辑
    // 距离护栏兜底）。全部行都找不到（空输出/完全乱码）才返回空列表=整批失败。
    const QHash<int, QString> byIndex = parseNumberedLineMap(out);
    QVector<QString> result(expected);
    int found = 0;
    for (int i = 0; i < expected; ++i) {
        const QHash<int, QString>::const_iterator it = byIndex.constFind(i + 1);
        if (it != byIndex.cend()) {
            result[i] = it.value();
            ++found;
        }
    }
    if (found == expected)
        return result; // 全齐：严格路径
    // 缺行 → 合并行恢复：恢复链要求 1..N 完整闭合（全局约束强），成功时**整体采用**——
    // 严格路径的行首匹配在无换行长行里只会命中第 1 行的整段文本，须整体让位
    const QVector<QString> recovered = splitMergedNumberedLines(stripAnsi(out), expected);
    if (!recovered.isEmpty())
        return recovered;
    // 恢复失败 → 严格路径部分采纳：找到的行照常修正，缺失行留空（保留原文）。
    // 但**行内还嵌着行号标记**的严格行不可信——无换行长行里行首锚定会把后续行
    // 并进第 1 行（实测 "1. 甲乙丙丁3. 戊己庚辛" 吞成一行），整行丢弃保原文。
    // 分隔符后紧跟数字的不算（3.14、12:30、25.3 这类数值是正文，不是行号）
    static const QRegularExpression inlineMarker(
        QStringLiteral("\\d\\s*[.、:：)）](?!\\s*\\d)"));
    for (int i = 0; i < expected; ++i)
        if (!result[i].isEmpty() && inlineMarker.match(result[i]).hasMatch())
            result[i].clear();
    return found > 0 ? result : QVector<QString>(); // 一行都没找到=整批失败
}

namespace {
// 请求体公共字段（文本/多模态共用）
QJsonObject baseBody(const ChatParams &params)
{
    const QString model = params.model.isEmpty() ? onlineChatModel() : params.model;
    QJsonObject body;
    body.insert(QStringLiteral("model"), model);
    body.insert(QStringLiteral("temperature"), params.temperature);
    if (params.presencePenalty > 0.0)
        body.insert(QStringLiteral("presence_penalty"), params.presencePenalty);
    body.insert(QStringLiteral("max_tokens"), params.maxNewTokens);
    body.insert(QStringLiteral("stream"), params.stream);
    // GLM-4.7/5 系列默认开启思考；本产品的提示词/预算按非思考模型设计，统一关闭。
    // 只对智谱模型加该字段，避免把非标准参数发给其它 OpenAI 兼容服务。
    if (params.disableThinking) {
        const QString lower = model.toLower();
        if (lower.startsWith(QStringLiteral("glm-4.7"))
            || lower.startsWith(QStringLiteral("glm-5"))) {
            body.insert(QStringLiteral("thinking"),
                        QJsonObject{{QStringLiteral("type"), QStringLiteral("disabled")}});
        }
    }
    return body;
}
} // namespace

QNetworkReply *postChat(const QString &prompt, const ChatParams &params,
                        const std::function<void(const QString &)> &ok,
                        const std::function<void(const QString &)> &fail,
                        const std::function<void(const QString &)> &onDelta)
{
    QJsonObject body = baseBody(params);
    body.insert(QStringLiteral("messages"),
                QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                       {QStringLiteral("content"), prompt}}});
    return postChatImpl(body, params, ok, fail, onDelta);
}

QNetworkReply *postVisionChat(const QString &prompt, const QStringList &jpegPaths,
                              const ChatParams &params,
                              const std::function<void(const QString &)> &ok,
                              const std::function<void(const QString &)> &fail,
                              const std::function<void(const QString &)> &onDelta)
{
    // 视觉调用走独立端点/Key/模型（设置留空=跟随主 API 配置）。主 API 为 DeepSeek
    // 等纯文本服务时，视觉兜底可单独指向智谱等视觉服务商；模型留空时默认
    // glm-4v-flash，防调用方漏填误用纯文本主模型
    ChatParams vp = params;
    if (vp.endpoint.isEmpty())
        vp.endpoint = visionChatEndpoint();
    if (vp.apiKey.isEmpty())
        vp.apiKey = visionApiKey();
    if (vp.model.isEmpty())
        vp.model = AppSettings::llmApiVisionModel().isEmpty()
                       ? QStringLiteral("glm-4v-flash")
                       : AppSettings::llmApiVisionModel();
    QJsonObject body = baseBody(vp);
    // 多模态消息：文本 + 逐帧 base64 图片（OpenAI 兼容 content 数组格式）
    QJsonArray content;
    content.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                               {QStringLiteral("text"), prompt}});
    for (const QString &jpegPath : jpegPaths) {
        QFile img(jpegPath);
        if (!img.open(QIODevice::ReadOnly))
            continue;
        content.append(
            QJsonObject{{QStringLiteral("type"), QStringLiteral("image_url")},
                        {QStringLiteral("image_url"),
                         QJsonObject{{QStringLiteral("url"),
                                      QStringLiteral("data:image/jpeg;base64,%1")
                                          .arg(QString::fromUtf8(img.readAll().toBase64()))}}}});
    }
    body.insert(QStringLiteral("messages"),
                QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                       {QStringLiteral("content"), content}}});
    return postChatImpl(body, vp, ok, fail, onDelta);
}

bool parseSseFrame(const QByteArray &frame, QString *delta, bool *done, QString *error,
                   qint64 *usagePrompt, qint64 *usageCompletion)
{
    if (delta)
        delta->clear();
    if (done)
        *done = false;
    if (error)
        error->clear();

    bool sawData = false;
    const QList<QByteArray> lines = frame.split('\n');
    for (QByteArray line : lines) {
        line = line.trimmed(); // 顺带吃掉 CRLF 的 \r
        if (!line.startsWith(QByteArrayLiteral("data:")))
            continue; // 空行、: 开头的 keep-alive 注释、event: 行都跳过
        sawData = true;
        const QByteArray payload = line.mid(5).trimmed();
        if (payload.isEmpty())
            continue;
        if (payload == QByteArrayLiteral("[DONE]")) {
            if (done)
                *done = true;
            continue;
        }
        const QJsonObject obj = QJsonDocument::fromJson(payload).object();
        // usage token（通常在最后一个 chunk；OpenAI 兼容 stream 惯例）——见到即记录
        if (usagePrompt || usageCompletion) {
            const QJsonObject us = obj.value(QStringLiteral("usage")).toObject();
            if (!us.isEmpty()) {
                if (usagePrompt)
                    *usagePrompt = us.value(QStringLiteral("prompt_tokens")).toVariant().toLongLong();
                if (usageCompletion)
                    *usageCompletion =
                        us.value(QStringLiteral("completion_tokens")).toVariant().toLongLong();
            }
        }
        // 帧内错误：{"error":{"message":"…"}}
        const QString errMsg = obj.value(QStringLiteral("error"))
                                   .toObject()
                                   .value(QStringLiteral("message"))
                                   .toString();
        if (!errMsg.isEmpty()) {
            if (error)
                *error = errMsg;
            continue;
        }
        // 首个 delta 帧只有 role、末帧 content 为空串，都取不到内容 → 留空跳过
        const QString piece = obj.value(QStringLiteral("choices"))
                                  .toArray()
                                  .at(0)
                                  .toObject()
                                  .value(QStringLiteral("delta"))
                                  .toObject()
                                  .value(QStringLiteral("content"))
                                  .toString();
        if (delta)
            *delta += piece;
    }
    return sawData;
}

int drainSseFrames(const QByteArray &buf, int *pos,
                   const std::function<void(const QByteArray &)> &onFrame)
{
    if (!pos)
        return 0;
    int count = 0;
    int sep = -1;
    while ((sep = buf.indexOf(QByteArrayLiteral("\n\n"), *pos)) >= 0) {
        const QByteArray frame = buf.mid(*pos, sep - *pos);
        *pos = sep + 2;
        ++count;
        if (onFrame)
            onFrame(frame);
    }
    return count;
}

// ---- 模型档位（2026-11-12）----
// QSettings llm/apiTier："free"（默认）= 免费档并发红线实测 2；"paid" = 收费档，
// 放宽并发/块大小以逼近模型上限。云端闸（tierCap）与校对/翻译的分层并发都按此取值；
// 各二进制读各自 QSettings 命名空间（主程序无此键 → 默认 free，行为不变）。
bool cloudTierPaid()
{
    QSettings s;
    return s.value(QStringLiteral("llm/apiTier"), QStringLiteral("free"))
               .toString()
               .compare(QStringLiteral("paid"), Qt::CaseInsensitive) == 0;
}

int cloudMaxInFlight()
{
    return cloudTierPaid() ? 6 : 2;
}

} // namespace LlmUtils