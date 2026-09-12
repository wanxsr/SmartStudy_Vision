#include "cliplabeler.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QFileInfo>
#include <QProcess>
#include <QtConcurrent>
#include <algorithm>

// ===== ClipLabeler 实现 =====
// 断点标签提示词：只出"行号. 关键词短语"，宁缺毋滥不解释；同一批 ≤15 个断点，
// 一次 llama-cli 单轮调用（-st 新版必须，缺省会进交互等 stdin），行号解析复用 LlmUtils。

namespace {

QString hms(qint64 ms)
{
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

QString buildPrompt(const QVector<QPair<qint64, qint64>> &ranges,
                    const QVector<QString> &texts, int from, int count)
{
    QString p = QStringLiteral(
        "你是课堂视频断点标注助手。下面按行给出视频某一小段的字幕文本（带时间）。\n"
        "为每行提取 2~4 个关键词短语，概括这段讲了什么，供复习跳转时一目了然。\n"
        "规则：\n"
        "1. 行号与输入一一对应，每行格式固定为：行号. 关键词短语；\n"
        "2. 关键词用中文顿号或“ / ”分隔，整行不超过 30 字；\n"
        "3. 只输出关键词短语，禁止括号注释、解释、句子复述。\n\n"
        "断点内容：\n");
    for (int i = 0; i < count; ++i) {
        const int idx = from + i;
        const qint64 a = ranges[idx].first, b = ranges[idx].second;
        const QString span = b > a ? QStringLiteral("%1-%2").arg(hms(a), hms(b))
                                   : QStringLiteral("%1").arg(hms(a));
        p += QStringLiteral("%1. [%2] %3\n").arg(i + 1).arg(span, texts.at(idx));
    }
    return p;
}

} // namespace

ClipLabeler::ClipLabeler(QObject *parent)
    : QObject(parent)
{
    m_cli = LlmUtils::locateLlamaCli();
    m_model = LlmUtils::locateGguf(AppSettings::polishModelPath(),
                                   QStringList{QStringLiteral("1.5b")});
    if (available())
        Logger::instance().info(QStringLiteral("断点 AI 打关键词：已就绪(%1 + %2)")
                                    .arg(QFileInfo(m_cli).fileName(),
                                         QFileInfo(m_model).fileName()));
    else
        Logger::instance().info(QStringLiteral("断点 AI 打关键词：未找到 llama-cli/校对模型，暂不启用"));
}

ClipLabeler::~ClipLabeler()
{
    stop();
}

bool ClipLabeler::available() const
{
    return !m_cli.isEmpty() && QFileInfo::exists(m_cli) && !m_model.isEmpty()
           && QFileInfo::exists(m_model);
}

void ClipLabeler::labelAsync(const QString &videoPath,
                             const QVector<QPair<qint64, qint64>> &ranges,
                             const QVector<QString> &texts)
{
    if (videoPath.isEmpty() || ranges.isEmpty() || ranges.size() != texts.size())
        return;
    if (!available()) {
        emit failed(videoPath, QStringLiteral("未找到 llama-cli / 校对模型，无法 AI 打关键词"));
        return;
    }
    Job job;
    job.path = videoPath;
    job.ranges = ranges;
    job.texts = texts;
    m_queue.append(job);
    processQueue();
}

void ClipLabeler::stop()
{
    ++m_generation;
    m_queue.clear();
    m_busy = false;
    // 不要在 GUI 线程碰 worker 正在 waitForReadyRead 的 QProcess（跨线程竞态，实测 ntdll 0xc000000d 崩溃）：
    // 代次已 ++，worker 循环检测到后会自行 kill 并退出；此处只需释放成员引用
    m_proc.reset();
}

void ClipLabeler::processQueue()
{
    if (m_busy || m_queue.isEmpty())
        return;
    m_busy = true;
    const Job job = m_queue.takeFirst();
    const int gen = m_generation.load();
    const int total = job.texts.size();
    auto ctx = std::make_shared<Ctx>();
    ctx->labels.resize(total);
    emit stateChanged(QStringLiteral("AI 打关键词：%1 个断点").arg(total));
    runNextChunk(gen, job, 0, ctx);
}

void ClipLabeler::runNextChunk(int gen, const Job &job, int from,
                               const std::shared_ptr<Ctx> &ctx)
{
    const int total = job.texts.size();
    if (gen != m_generation.load())
        return; // stop() 已作废
    if (from >= total) {
        finishJob(gen, job, ctx);
        return;
    }
    const int count = qMin(15, total - from);
    const int maxNew = qBound(128, count * 60, 1024);
    const QString prompt = buildPrompt(job.ranges, job.texts, from, count);
    const QString cli = m_cli, model = m_model;

    auto proc = std::make_shared<QProcess>();
    m_proc = proc;
    proc->setProgram(cli);
    proc->setArguments({QStringLiteral("-m"), model,
                        QStringLiteral("--temp"), QStringLiteral("0.2"),
                        QStringLiteral("-c"), QStringLiteral("8192"),
                        QStringLiteral("-n"), QString::number(maxNew),
                        QStringLiteral("--no-display-prompt"),
                        QStringLiteral("-st"),
                        QStringLiteral("-p"), prompt});
    emit stateChanged(QStringLiteral("AI 打关键词：第 %1 段…").arg(from / count + 1));
    QtConcurrent::run([this, proc, gen, job, from, count, ctx]() {
        proc->start();
        if (!proc->waitForStarted(15000)) {
            QMetaObject::invokeMethod(this,
                                      [this, gen, job, from, count, ctx]() {
                                          if (gen != m_generation.load())
                                              return;
                                          ctx->anyFail = true;
                                          ctx->done += count;
                                          runNextChunk(gen, job, from + count, ctx);
                                      },
                                      Qt::QueuedConnection);
            return;
        }
        QByteArray out;
        while (proc->state() == QProcess::Running) {
            if (gen != m_generation.load()) { // stop() 叫停：杀进程并放弃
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
        const QVector<QString> parsed = LlmUtils::parseNumberedLines(QString::fromUtf8(out), count);
        QMetaObject::invokeMethod(this,
                                  [this, gen, job, from, count, ctx, parsed]() {
                                      if (gen != m_generation.load())
                                          return;
                                      if (parsed.size() == count) {
                                          for (int i = 0; i < count; ++i)
                                              ctx->labels[from + i] = parsed.at(i);
                                      } else {
                                          ctx->anyFail = true; // 该批行号对不上：保留原标签
                                      }
                                      ctx->done += count;
                                      runNextChunk(gen, job, from + count, ctx);
                                  },
                                  Qt::QueuedConnection);
    });
}

void ClipLabeler::finishJob(int gen, const Job &job, const std::shared_ptr<Ctx> &ctx)
{
    if (gen != m_generation.load())
        return;
    m_busy = false;
    m_proc.reset();
    const int labeled = std::count_if(ctx->labels.begin(), ctx->labels.end(),
                                      [](const QString &s) { return !s.isEmpty(); });
    if (ctx->anyFail)
        Logger::instance().warn(QStringLiteral("AI 打关键词：部分断点批次解析失败，保留原标签"));
    emit finished(job.path, ctx->labels);
    processQueue(); // 继续下一批任务
}