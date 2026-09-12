#include "summarygenerator.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QUrl>
#include <QtConcurrent>

namespace {

constexpr int kShortCharLimit = 3500;   // 转录全文字符数低于此 → 单次调用
constexpr int kMapCuesPerChunk = 40;    // 长转录：每块字幕条数
constexpr int kMapOverlapCues = 3;      // 块间重叠，避免在长句中间劈开
constexpr int kMaxBatch = 10;           // 合并阶段：每批最多段数（控制单次输入长度）

// 默认在线服务：智谱开放平台 GLM-4-Flash（免费），OpenAI 兼容 chat/completions 端点。
// 用户可在设置里替换为任意 OpenAI 兼容服务（DeepSeek/Kimi/SiliconFlow/本地 vLLM 等）。
constexpr const char *kDefaultApiBase =
    "https://open.bigmodel.cn/api/paas/v4/chat/completions";
constexpr const char *kDefaultApiModel = "glm-4-flash";
constexpr int kOnlineTimeoutMs = 120000; // 单次请求超时

QString hms(qint64 sec)
{
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2")
        .arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

QString chunkTranscript(const QVector<Subtitle::Cue> &cues)
{
    QString t;
    for (const Subtitle::Cue &c : cues)
        t += QStringLiteral("[%1] %2\n").arg(hms(c.start / 1000), c.text);
    return t;
}

QString buildSinglePrompt(const QString &transcript)
{
    return QStringLiteral(
        "你是课堂视频笔记整理助手。下面是视频字幕转录(每行带时间)。请生成结构化中文笔记，直接输出：\n"
        "1) 一句话概述本视频主题\n"
        "2) 按内容顺序列出要点(每条尽量标注大致时间，参考字幕时间)\n"
        "3) 给学习者的总结建议(2-3 条)\n\n"
        "转录：\n%1").arg(transcript);
}

QString buildMapPrompt(const QString &chunkTranscript)
{
    return QStringLiteral(
        "你是课堂视频笔记整理助手。下面是视频字幕的一段(带时间)。"
        "请用简洁要点列出这一段讲了哪些实质内容，每条要点前标注大致时间段(如 [12:34-13:00]，参考字幕时间)。"
        "直接给要点，不要客套、不要复述整句。\n\n"
        "字幕：\n%1").arg(chunkTranscript);
}

QString buildCollapsePrompt(const QStringList &items)
{
    QString body;
    for (int i = 0; i < items.size(); ++i)
        body += QStringLiteral("=== 第%1段要点 ===\n%2\n").arg(i + 1).arg(items.at(i));
    return QStringLiteral(
        "你是课堂视频笔记整理助手。下面是同一视频多段字幕的要点，内容有重复。"
        "请合并去重，整理成一份紧凑的要点列表，按时间顺序，每点带大致时间段。直接输出要点列表：\n\n%1").arg(body);
}

QString buildFinalPrompt(const QStringList &bulletItems)
{
    QString body;
    for (int i = 0; i < bulletItems.size(); ++i)
        body += QStringLiteral("=== 第%1部分 ===\n%2\n").arg(i + 1).arg(bulletItems.at(i));
    return QStringLiteral(
        "你是课堂视频笔记整理助手。下面是视频各部分的要点。请整合为一份结构化中文笔记，直接输出：\n"
        "1) 一句话概述主题\n"
        "2) 按时间顺序分节列出要点(每节带大致时间)\n"
        "3) 给学习者的总结建议(2-3 条)\n\n%1").arg(body);
}

// 用户填的可能是 base（…/v1 / …/v4）或完整端点，统一补全为 chat/completions
QString chatEndpoint()
{
    QString ep = AppSettings::llmApiBase();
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

QString onlineModel()
{
    QString m = AppSettings::llmApiModel();
    return m.isEmpty() ? QString::fromLatin1(kDefaultApiModel) : m;
}

bool onlineConfigured()
{
    return AppSettings::llmProvider() == QStringLiteral("openai")
           && !AppSettings::llmApiKey().isEmpty();
}

} // namespace

SummaryGenerator::SummaryGenerator(QObject *parent)
    : QObject(parent)
{
    m_cli = LlmUtils::locateLlamaCli();
    // 本地优先 3B（轻、快，开游戏也基本不慌）；7B/更大可用设置「总结模型」显式切回
    m_model = LlmUtils::locateGguf(AppSettings::summaryModelPath(),
                                   QStringList{QStringLiteral("3b"), QStringLiteral("7b"),
                                               QStringLiteral("8b"), QStringLiteral("14b"),
                                               QStringLiteral("4b")},
                                   QStringList{QStringLiteral("1.5b")});
    if (onlineConfigured()) {
        Logger::instance().info(QStringLiteral("内容总结：在线 API 模式（%1 @ %2）")
                                    .arg(onlineModel(), chatEndpoint()));
    } else if (available()) {
        Logger::instance().info(QStringLiteral("内容总结：本地模式已就绪(%1 + %2)；"
                                               "在设置里填在线 API Key 可改用免费大模型")
                                    .arg(QFileInfo(m_cli).fileName(),
                                         QFileInfo(m_model).fileName()));
    } else {
        Logger::instance().info(QStringLiteral(
            "内容总结：不可用（未配置在线 API Key，且缺 llama-cli/总结模型）"));
    }
}

SummaryGenerator::~SummaryGenerator()
{
    stop();
}

bool SummaryGenerator::available() const
{
    if (onlineConfigured())
        return true; // 在线已配 Key
    // 本地：llama-cli + 总结模型齐备
    return !m_cli.isEmpty() && QFileInfo::exists(m_cli) && !m_model.isEmpty()
           && QFileInfo::exists(m_model);
}

void SummaryGenerator::stop()
{
    ++m_generation;
    m_chunkQueue.clear();
    m_mapOut.clear();
    m_busy = false;
    if (m_reply) {
        QNetworkReply *r = m_reply;
        m_reply = nullptr;
        r->abort(); // 中止在跑请求；finished 回调里代次校验会丢弃结果
    }
    if (auto p = m_proc) {
        if (p->state() == QProcess::Running) {
            const auto sp = p;
            QtConcurrent::run([sp]() {
                if (sp->state() == QProcess::Running) {
                    sp->kill();
                    sp->waitForFinished(3000);
                }
            });
        }
        m_proc.reset();
    }
}

void SummaryGenerator::generateAsync(const QString &videoPath,
                                     const QVector<Subtitle::Cue> &cues)
{
    if (cues.isEmpty() || videoPath.isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有总结在生成中"));
        return;
    }
    // 后端解析：设置选在线且已配 Key → 在线；否则本地。在线配置不全而本地可用时回退本地。
    const bool wantOnline = AppSettings::llmProvider() == QStringLiteral("openai");
    const bool haveKey = !AppSettings::llmApiKey().isEmpty();
    const bool localReady = !m_cli.isEmpty() && QFileInfo::exists(m_cli)
                            && !m_model.isEmpty() && QFileInfo::exists(m_model);
    if (wantOnline && haveKey) {
        m_useOnline = true;
    } else if (localReady) {
        if (wantOnline)
            Logger::instance().info(QStringLiteral(
                "内容总结：未配置在线 API Key，本次改用本地模型"));
        m_useOnline = false;
    } else if (wantOnline) {
        emit failed(videoPath, QStringLiteral(
                                   "在线 API 未配置 Key：请在 设置→通用→在线大模型 API 填入 API Key"
                                   "（默认免费大模型 GLM-4-Flash，注册即得），或改用本地模型"));
        return;
    } else {
        emit failed(videoPath,
                    QStringLiteral("本地总结模型未就绪（缺 llama-cli 或 GGUF 模型）"));
        return;
    }
    m_busy = true;
    const int gen = ++m_generation;
    m_proc.reset();
    m_reply = nullptr;

    qint64 total = 0;
    for (const Subtitle::Cue &c : cues)
        total += c.text.size();

    // 短转录：一次调用直接出结构化笔记
    if (total <= kShortCharLimit) {
        emit stateChanged(m_useOnline ? QStringLiteral("在线生成总结…")
                                      : QStringLiteral("生成总结…"));
        runPrompt(gen, videoPath, buildSinglePrompt(chunkTranscript(cues)), 2048,
                  [this, gen, videoPath](const QString &out) {
                      finish(gen, videoPath, {out});
                  },
                  [this, gen, videoPath](const QString &reason) {
                      finishFail(gen, videoPath, reason);
                  });
        return;
    }

    // 长转录：map 分块 → 合并 → 终稿
    QStringList prompts;
    int i = 0;
    while (i < cues.size()) {
        const int skip = qMin(kMapCuesPerChunk, cues.size() - i);
        const int end = (i + skip < cues.size())
                            ? qMin(i + skip + kMapOverlapCues, cues.size())
                            : i + skip;
        prompts << buildMapPrompt(chunkTranscript(cues.mid(i, end - i)));
        i += skip;
    }
    m_chunkQueue = prompts;
    m_mapOut.clear();
    emit stateChanged(QStringLiteral("汇总字幕要点(%1 段)…").arg(prompts.size()));
    runMapNext(gen, videoPath);
}

void SummaryGenerator::runMapNext(int gen, const QString &path)
{
    if (gen != m_generation.load())
        return;
    if (m_chunkQueue.isEmpty()) {
        collapseList(gen, path);
        return;
    }
    const QString prompt = m_chunkQueue.takeFirst();
    runPrompt(gen, path, prompt, 1024,
              [this, gen, path](const QString &out) {
                  if (gen != m_generation.load())
                      return;
                  if (!out.trimmed().isEmpty())
                      m_mapOut << out.trimmed();
                  runMapNext(gen, path);
              },
              [this, gen, path](const QString &) {
                  if (gen != m_generation.load())
                      return;
                  if (m_mapOut.isEmpty() && m_chunkQueue.isEmpty())
                      finishFail(gen, path, QStringLiteral("要点提取失败"));
                  else
                      runMapNext(gen, path); // 单块失败跳过继续
              });
}

void SummaryGenerator::collapseList(int gen, const QString &path)
{
    if (gen != m_generation.load())
        return;
    if (m_mapOut.isEmpty()) {
        finishFail(gen, path, QStringLiteral("未提取到要点"));
        return;
    }
    if (m_mapOut.size() <= kMaxBatch) {
        runFinal(gen, path, m_mapOut);
        return;
    }
    // 超过一批：分组再合并，复用 runMapNext 表驱动
    QStringList groups;
    for (int i = 0; i < m_mapOut.size(); i += kMaxBatch)
        groups << buildCollapsePrompt(m_mapOut.mid(i, kMaxBatch));
    m_chunkQueue = groups;
    m_mapOut.clear();
    emit stateChanged(QStringLiteral("合并要点…"));
    runMapNext(gen, path);
}

void SummaryGenerator::runFinal(int gen, const QString &path, const QStringList &bulletItems)
{
    if (gen != m_generation.load())
        return;
    emit stateChanged(m_useOnline ? QStringLiteral("在线生成总结…")
                                  : QStringLiteral("生成总结…"));
    runPrompt(gen, path, buildFinalPrompt(bulletItems), 2048,
              [this, gen, path](const QString &out) { finish(gen, path, {out}); },
              [this, gen, path](const QString &reason) { finishFail(gen, path, reason); });
}

void SummaryGenerator::finish(int gen, const QString &path, const QStringList &items)
{
    if (gen != m_generation.load())
        return;
    m_busy = false;
    m_proc.reset();
    m_reply = nullptr;
    const QString text = items.isEmpty() ? QString() : items.first().trimmed();
    if (text.isEmpty()) {
        emit failed(path, QStringLiteral("模型输出为空"));
        return;
    }
    emit finished(path, text);
}

void SummaryGenerator::finishFail(int gen, const QString &path, const QString &reason)
{
    if (gen != m_generation.load())
        return;
    m_busy = false;
    m_proc.reset();
    m_reply = nullptr;
    emit failed(path, reason);
}

void SummaryGenerator::runPrompt(int gen, const QString &path, const QString &prompt,
                                 int maxNewTokens,
                                 const std::function<void(const QString &out)> &ok,
                                 const std::function<void(const QString &reason)> &fail)
{
    if (!m_useOnline) {
        runLocalPrompt(gen, prompt, maxNewTokens, ok, fail);
        return;
    }
    // 在线请求失败 → 若本地模型就绪则自动回退本地重跑同一提示词（只回退一次：
    // 回退后 m_useOnline=false，后续全部走本地，不再反复撞网络）
    runOnlinePrompt(gen, prompt, maxNewTokens, ok,
                    [this, gen, path, prompt, maxNewTokens, ok, fail](const QString &reason) {
                        if (gen != m_generation.load())
                            return;
                        const bool localReady = !m_cli.isEmpty() && QFileInfo::exists(m_cli)
                                                && !m_model.isEmpty()
                                                && QFileInfo::exists(m_model);
                        if (!localReady) {
                            fail(reason);
                            return;
                        }
                        Logger::instance().warn(QStringLiteral(
                            "内容总结：在线 API 不可用(%1) → 自动改用本地模型").arg(reason));
                        emit stateChanged(QStringLiteral("在线 API 不可用，改用本地模型…"));
                        m_useOnline = false;
                        runLocalPrompt(gen, prompt, maxNewTokens, ok, fail);
                    });
}

void SummaryGenerator::runOnlinePrompt(int gen, const QString &prompt, int maxNewTokens,
                                       const std::function<void(const QString &out)> &ok,
                                       const std::function<void(const QString &reason)> &fail)
{
    if (!m_nam)
        m_nam = new QNetworkAccessManager(this);
    const QString key = AppSettings::llmApiKey();

    QJsonObject body;
    body.insert(QStringLiteral("model"), onlineModel());
    body.insert(QStringLiteral("temperature"), 0.3);
    body.insert(QStringLiteral("max_tokens"), maxNewTokens);
    body.insert(QStringLiteral("stream"), false);
    body.insert(QStringLiteral("messages"),
                QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                       {QStringLiteral("content"), prompt}}});

    QNetworkRequest req{QUrl(chatEndpoint())};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Authorization", "Bearer " + key.toUtf8());
    req.setTransferTimeout(kOnlineTimeoutMs);

    QNetworkReply *reply = m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_reply = reply;
    const auto onFail = [this, gen, fail](const QString &reason) {
        if (gen != m_generation.load())
            return; // 已被 stop() 作废
        fail(reason);
    };
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, gen, ok, onFail]() {
                if (m_reply == reply)
                    m_reply = nullptr;
                reply->deleteLater();
                if (gen != m_generation.load())
                    return; // 已被 stop() 作废

                const QByteArray data = reply->readAll();
                // OpenAI 兼容错误体：{"error":{"message":"…"}}
                const QJsonObject errObj =
                    QJsonDocument::fromJson(data).object().value(QStringLiteral("error")).toObject();
                const QString errMsg = errObj.value(QStringLiteral("message")).toString();

                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (reply->error() != QNetworkReply::NoError) {
                    QString reason = QStringLiteral("网络错误：%1").arg(reply->errorString());
                    if (status > 0)
                        reason = QStringLiteral("在线 API HTTP %1：%2")
                                     .arg(status)
                                     .arg(errMsg.isEmpty() ? reply->errorString() : errMsg);
                    onFail(reason);
                    return;
                }
                if (status != 200) {
                    onFail(QStringLiteral("在线 API HTTP %1：%2")
                               .arg(status)
                               .arg(errMsg.isEmpty() ? QStringLiteral("服务异常") : errMsg));
                    return;
                }

                const QJsonObject root = QJsonDocument::fromJson(data).object();
                const QJsonObject msg =
                    root.value(QStringLiteral("choices")).toArray()
                        .at(0).toObject().value(QStringLiteral("message")).toObject();
                const QString text = msg.value(QStringLiteral("content")).toString().trimmed();
                if (text.isEmpty())
                    onFail(QStringLiteral("在线 API 返回为空"));
                else
                    ok(text);
            });
}

void SummaryGenerator::runLocalPrompt(int gen, const QString &prompt, int maxNewTokens,
                                      const std::function<void(const QString &out)> &ok,
                                      const std::function<void(const QString &reason)> &fail)
{
    auto proc = std::make_shared<QProcess>();
    proc->setProgram(m_cli);
    proc->setArguments({QStringLiteral("-m"), m_model,
                        QStringLiteral("--temp"), QStringLiteral("0.3"),
                        QStringLiteral("-c"), QStringLiteral("8192"),
                        QStringLiteral("-n"), QString::number(maxNewTokens),
                        QStringLiteral("--no-display-prompt"),
                        QStringLiteral("-st"), // 新版 llama-cli：单轮生成完即退出（缺省会进交互等 stdin）
                        QStringLiteral("-p"), prompt});
    m_proc = proc;
    QtConcurrent::run([this, proc, gen, ok, fail]() {
        proc->start();
        if (!proc->waitForStarted(30000)) {
            QMetaObject::invokeMethod(this,
                                      [gen, fail]() { fail(QStringLiteral("llama-cli 启动失败")); },
                                      Qt::QueuedConnection);
            return;
        }
        QByteArray out;
        out.reserve(1 << 20);
        while (proc->state() == QProcess::Running) {
            if (gen != m_generation.load()) {
                proc->kill();
                proc->waitForFinished(3000);
                return;
            }
            if (proc->waitForReadyRead(200))
                out += proc->readAllStandardOutput();
            else
                proc->readAllStandardError(); // 排空 llama 日志
        }
        out += proc->readAllStandardOutput();
        const bool norm = proc->exitStatus() == QProcess::NormalExit && proc->exitCode() == 0;
        const QString text = QString::fromUtf8(out).trimmed();
        QMetaObject::invokeMethod(this,
                                  [this, gen, norm, text, ok, fail]() {
                                      if (gen == m_generation.load()) {
                                          if (norm && !text.isEmpty())
                                              ok(text);
                                          else
                                              fail(QStringLiteral("llama-cli 生成失败"));
                                      }
                                  },
                                  Qt::QueuedConnection);
    });
}
