#include "textpolisher.h"

#include "llamaserver.h"
#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"
#include "subtitlestore.h"

#include <QApplication>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSemaphore>
#include <QtConcurrent>
#include <algorithm>
#include <memory>

// ===== TextPolisher 实现 =====
// 每批字幕(一块)的校对 = 一次本地 LLM 单轮调用：提示词要求"只纠错不改写、行号一一对应"，
// 低温度(0.1)抑制发挥；输出按行号解析并与原文逐行对齐，行数不匹配则整批丢弃保留原文。
// 校对在 QtConcurrent 工作线程执行，同一时刻最多一个作业，作业按序排队。
// 推理通道两级：常驻 llama-server（HTTP，模型只加载一次，块间省 ~10s）优先；
// 服务不可用/启动失败 → 回退 llama-cli 进程路径（旧行为，冷启动但零依赖）。
// HTTP 请求在工作线程发起、经 invokeMethod 转到 GUI 线程执行（QNetworkAccessManager
// 线程约束），worker 用信号量阻塞等结果——与旧的 QProcess 轮询等待同构。

namespace {

// 校对提示词：只改确凿同音错/错别字，宁缺毋滥；行号一一对应，禁止括号注释、禁止改写增删。
// 实测小模型(1.5b)会"很有把握地"乱猜或加词，必须用"不猜不改"强约束 + finishJob 的编辑距离护栏兜底。
QString buildPrompt(const QVector<Subtitle::Cue> &cues)
{
    QString text = QStringLiteral(
        "你是字幕校对员。下面是一段语音识别得到的视频字幕，里面混入了同音字错误和错别字。请逐行校对：\n"
        "规则：\n"
        "1. 只有当你确定某个字明显是错别字、能给出正确写法时才修改；稍有疑虑就原样保留，不猜不改；\n"
        "2. 每行仅修正该行内的文字，可补标点；严禁增删字词、改写句式、合并拆分或翻译；\n"
        "3. 专有名词、英文、数字保持原样；中文数字(一/二/三…)与阿拉伯数字(1/2/3…)不得互相转换；不得使用上标/下标等特殊字符（如 ₁₂₃、x²、CO₂），化学式与编号一律写普通字符；\n"
        "4. 输出行数和顺序必须与输入完全一致，每行格式固定为：行号. 修正后文本；每一行必须独占一行，行与行之间必须换行分隔，严禁把多个行号写在同一行、严禁合并或省略任何行；\n"
        "5. 只要输出修正后的字幕，禁止括号注释、禁止解释说明。\n\n"
        "文本：\n");
    for (int i = 0; i < cues.size(); ++i)
        text += QStringLiteral("%1. %2\n").arg(i + 1).arg(cues.at(i).text);
    return text;
}

// 修正行与原句的编辑距离护栏：距离超过阈值说明模型可能大面积改写/插入虚构内容，
// 该行不采纳（保留原文）。阈值=2 起（单/双字错更），随长度放宽到原长的 1/3。
int editDistance(const QString &a, const QString &b)
{
    const int n = a.size(), m = b.size();
    if (n == 0)
        return m;
    if (m == 0)
        return n;
    QVector<int> prev(m + 1), cur(m + 1);
    for (int j = 0; j <= m; ++j)
        prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = qMin(qMin(cur[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
        }
        std::swap(prev, cur);
    }
    return prev[m];
}

bool editDistanceWithinLimit(const QString &orig, const QString &corr)
{
    return editDistance(orig, corr) <= qMax(2, orig.size() / 3);
}

// 下标/上标/全角数字字母等"格式字符"：校对不应引入这类字符。
static bool isScriptChar(QChar c)
{
    const ushort u = c.unicode();
    return (u >= 0x2070 && u <= 0x209C)          // 上标 ⁰¹²… 与下标 ₀₁₂… ₐₑ…
           || u == 0x00B2 || u == 0x00B3 || u == 0x00B9 // ² ³ ¹
           || (u >= 0xFF10 && u <= 0xFF19)        // 全角数字 ０-９
           || (u >= 0xFF21 && u <= 0xFF3A)        // 全角大写 Ａ-Ｚ
           || (u >= 0xFF41 && u <= 0xFF5A);       // 全角小写 ａ-ｚ
}

static bool isCjkNumeral(QChar c)
{
    return QStringLiteral("零一二三四五六七八九十百千万两").contains(c);
}

// 数字/格式安全护栏：校对只允许改同音错字，禁止把数字↔中文数字互相转换、
// 或引入下标/上标等格式化字符（1.5B 模型爱把"一"改成"1"、把 CO2 写成 CO₂）。
// 返回 true = 该改动属"格式规范化"而非纠错，应回退保留原文。
bool isFormatNormalization(const QString &orig, const QString &corr)
{
    // 引入了原文没有的格式字符（下标/上标/全角）→ 不安全
    for (const QChar c : corr)
        if (isScriptChar(c) && !orig.contains(c))
            return true;
    // 数字 / 中文数字的数量分布发生变化 → 不安全（一→1、1→一 都拦）
    int od = 0, oc = 0, cd = 0, cc = 0;
    for (const QChar c : orig) {
        if (c.isDigit())
            ++od;
        else if (isCjkNumeral(c))
            ++oc;
    }
    for (const QChar c : corr) {
        if (c.isDigit())
            ++cd;
        else if (isCjkNumeral(c))
            ++cc;
    }
    return od != cd || oc != cc;
}

} // namespace

TextPolisher::TextPolisher(QObject *parent)
    : QObject(parent)
{
    m_cli = LlmUtils::locateLlamaCli();
    m_model = LlmUtils::locateGguf(AppSettings::polishModelPath(),
                                   QStringList{QStringLiteral("1.5b")});
    if (available()) {
        const QString via = LlamaServer::instance().available()
            ? QStringLiteral("常驻 llama-server（不可用时回退 llama-cli）")
            : QStringLiteral("llama-cli 进程");
        Logger::instance().info(QStringLiteral("AI 校对：已就绪(%1，经 %2)")
                                    .arg(QFileInfo(m_model).fileName(), via));
    } else if (m_model.isEmpty()) {
        // 常见原因：从不含 tools/llama 的旧目录启动（模型不随 exe 走）
        Logger::instance().info(QStringLiteral(
            "AI 校对：暂不启用（未找到 1.5B 校对模型 qwen2.5-1.5b-*.gguf；"
            "可用 tools/download_llm_models.sh 重新下载，或从发布包 tools/llama 拷入）"));
    } else {
        Logger::instance().info(QStringLiteral(
            "AI 校对：暂不启用（未找到 llama-server.exe / llama-cli.exe；"
            "请确认程序从含 tools/llama 的目录运行）"));
    }
}

TextPolisher::~TextPolisher()
{
    stop();
}

bool TextPolisher::available() const
{
    // 模型是两条通道的共同前提；推理通道二选一：常驻 server 或 llama-cli 进程
    if (m_model.isEmpty() || !QFileInfo::exists(m_model))
        return false;
    if (LlamaServer::instance().available())
        return true;
    return !m_cli.isEmpty() && QFileInfo::exists(m_cli);
}

void TextPolisher::polishAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues)
{
    if (!available() || cues.isEmpty() || videoPath.isEmpty())
        return;
    m_queue.append({videoPath, cues});
    processQueue();
}

void TextPolisher::cancelFor(const QString &videoPath)
{
    if (videoPath.isEmpty())
        return;
    // 该视频的排队校对块直接丢弃
    for (int i = m_queue.size() - 1; i >= 0; --i)
        if (m_queue.at(i).path == videoPath)
            m_queue.removeAt(i);
    // 在跑的块正是该视频 → 作废当前代次：worker 检测到代次不符会杀进程并放弃结果；
    // m_busy 复位后继续调度队列里其他视频的块
    if (m_busy && m_currentPath == videoPath) {
        m_generation.invalidate();
        m_busy = false;
        m_currentPath.clear();
        processQueue();
    }
}

void TextPolisher::stop()
{
    m_generation.invalidate();
    m_queue.clear();
    m_busy = false;
    m_currentPath.clear();
}

void TextPolisher::processQueue()
{
    if (m_busy || m_queue.isEmpty() || !available())
        return;
    const Job job = m_queue.takeFirst();
    m_busy = true;
    m_currentPath = job.path;
    const int gen = m_generation.current();
    const QString prompt = buildPrompt(job.cues);
    const int expected = job.cues.size();
    const int maxTokens = qBound(512, expected * 80, 4096);
    // m_proc 共享指针：stop() 需要能杀掉在跑的进程（cli 回退路径用；server 路径不启动它）
    auto proc = std::make_shared<QProcess>();
    m_proc = proc;
    proc->setProgram(m_cli);
    proc->setArguments({QStringLiteral("-m"), m_model,
                        QStringLiteral("--temp"), QStringLiteral("0.1"),
                        QStringLiteral("-c"), QStringLiteral("8192"),
                        QStringLiteral("-n"), QString::number(maxTokens),
                        QStringLiteral("--no-display-prompt"),
                        QStringLiteral("-st"), // 新版 llama-cli：单轮生成完即退出（缺省会进交互等 stdin）
                        QStringLiteral("-p"), prompt});
    const bool useServer = LlamaServer::instance().available();
    QtConcurrent::run([this, proc, gen, job, expected, prompt, maxTokens, useServer]() {
        QVector<QString> lines;
        bool done = false;
        if (useServer) {
            done = runServerChunk(gen, expected, prompt, maxTokens, &lines);
            if (gen != m_generation.current())
                return; // stop()/cancelFor() 已作废：结果丢弃，不回退不收尾
        }
        if (!done) {
            // 旧行为：llama-cli 进程路径（无 server 可用、启动失败或请求失败时回退）
            proc->start();
            if (!proc->waitForStarted(15000)) {
                QMetaObject::invokeMethod(this, [this, gen, job]() { finishJob(gen, job, {}); },
                                          Qt::QueuedConnection);
                return;
            }
            QByteArray out;
            while (proc->state() == QProcess::Running) {
                if (gen != m_generation.current()) { // stop() 已叫停：杀进程并放弃
                    proc->kill();
                    proc->waitForFinished(3000);
                    return;
                }
                if (proc->waitForReadyRead(200))
                    out += proc->readAllStandardOutput();
                else
                    proc->readAllStandardError(); // 排空日志
            }
            out += proc->readAllStandardOutput();
            lines = LlmUtils::parseNumberedLines(QString::fromUtf8(out), expected);
        }
        QMetaObject::invokeMethod(this,
                                  [this, gen, job, lines]() { finishJob(gen, job, lines); },
                                  Qt::QueuedConnection);
    });
}

// 本地 llama-server 通道（worker 线程内调用）：等服务就绪 → GUI 线程发 HTTP →
// 信号量等结果。返回 false = 服务不可用/失败（调用方回退 cli 进程路径）。
bool TextPolisher::runServerChunk(int gen, int expected, const QString &prompt, int maxTokens,
                                  QVector<QString> *lines)
{
    auto &srv = LlamaServer::instance();
    if (!srv.waitForReady(60000))
        return false; // 启动失败/超时（原因已由 server 记日志）
    auto sem = std::make_shared<QSemaphore>();
    auto out = std::make_shared<QString>();
    auto err = std::make_shared<QString>();
    // 网络请求必须在 GUI 线程发起（QNetworkAccessManager 归属约束）。捕获全用
    // shared_ptr 不持 this：TextPolisher 可能先于回调销毁（单例 srv 生命周期=进程，安全）。
    QMetaObject::invokeMethod(
        qApp,
        [&srv, sem, out, err, prompt, maxTokens]() {
            srv.touch(); // 重置 10 分钟空闲倒计时
            LlmUtils::ChatParams p;
            p.endpoint = srv.endpoint();
            p.model = srv.modelId();
            p.serviceLabel = QStringLiteral("本地 llama-server");
            p.temperature = 0.1;
            p.maxNewTokens = maxTokens;
            p.stream = false;
            p.timeoutMs = 120000;
            LlmUtils::postChat(prompt, p,
                               [out, sem](const QString &r) { *out = r; sem->release(); },
                               [err, sem](const QString &e) { *err = e; sem->release(); });
        },
        Qt::QueuedConnection);
    // 等待上限 = 服务超时 + 余量。取消无法中断在途请求（有界：1.5B 一块几十秒），
    // acquire 返回后 worker 交还控制权时按代次丢弃——与旧 cli 路径的取消粒度一致。
    if (!sem->tryAcquire(1, 150000))
        *err = QStringLiteral("等待本地服务响应超时");
    Q_UNUSED(gen);
    if (!err->isEmpty()) {
        Logger::instance().warn(
            QStringLiteral("AI 校对：本地 llama-server 调用失败（%1），本块回退 llama-cli")
                .arg(*err));
        return false;
    }
    *lines = LlmUtils::parseNumberedLines(*out, expected);
    return true;
}

void TextPolisher::finishJob(int gen, const Job &job, const QVector<QString> &lines)
{
    if (gen != m_generation.current())
        return; // 已被 stop()/cancelFor() 作废
    m_busy = false;
    m_currentPath.clear();
    if (!lines.isEmpty() && lines.size() == job.cues.size()) {
        // 原位替换文本（不动时间轴），写回存储
        QVector<Subtitle::Cue> cues = job.cues;
        int changed = 0;
        for (int i = 0; i < cues.size(); ++i) {
            const QString &corr = lines.at(i);
            if (!corr.isEmpty() && corr != cues.at(i).text
                && editDistanceWithinLimit(cues.at(i).text, corr)
                && !isFormatNormalization(cues.at(i).text, corr)) {
                cues[i].text = corr;
                ++changed;
            }
        }
        QVector<Subtitle::Cue> store = SubtitleStore::instance().cues(job.path);
        for (const Subtitle::Cue &c : cues) {
            for (Subtitle::Cue &sc : store) {
                if (sc.start == c.start && sc.end == c.end && sc.text != c.text) {
                    sc.text = c.text;
                    break;
                }
            }
        }
        SubtitleStore::instance().setCues(job.path, store);
        emit polished(job.path);
        Logger::instance().info(QStringLiteral("AI 校对：修正 %1/%2 行(%3)")
                                    .arg(changed)
                                    .arg(cues.size())
                                    .arg(QFileInfo(job.path).fileName()));
    } else {
        Logger::instance().warn(QStringLiteral("AI 校对：行对齐失败，本窗口保留原文(%1 行 -> %2)")
                                    .arg(job.cues.size())
                                    .arg(lines.size()));
    }
    emit chunkFinished(job.path); // 本块流程结束（成功/失败都通知，供按块计数的调用方推进）
    processQueue(); // 继续下一个窗口
}
