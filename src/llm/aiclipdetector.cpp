#include "aiclipdetector.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QFileInfo>
#include <QProcess>
#include <QtConcurrent>
#include <algorithm>

// ===== AiClipDetector 实现 =====
// 分块提示词输出"行号. 主题关键词"，行号是整片全局编号，解析后按行号落到 cue.start。
// 小模型容易把相邻块结尾重复成断点：合并后再做 18s 去重（保留更早的）。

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

// 字幕 → 全局编号行（N. [MM:SS] 文本）
QStringList buildLines(const QVector<Subtitle::Cue> &cues)
{
    QStringList lines;
    lines.reserve(cues.size());
    for (int i = 0; i < cues.size(); ++i)
        lines << QStringLiteral("%1. [%2] %3")
                     .arg(i + 1).arg(hms(cues.at(i).start), cues.at(i).text.trimmed());
    return lines;
}

// 按"行数 ≤65 且总量 ≤~2600 字"切块，返回 [起点索引, 行数] 列表。
// 识别用的是 7B 模型(内存大)，上下文取 -c 4096，块需比 1.5B 更小以留足 KV 空间。
QVector<QPair<int, int>> buildChunks(const QStringList &lines)
{
    QVector<QPair<int, int>> ranges;
    constexpr int kMaxLines = 65;
    constexpr int kMaxChars = 2600;
    int i = 0, n = lines.size();
    while (i < n) {
        int j = i, chars = 0;
        while (j < n && (j - i) < kMaxLines) {
            const int c = lines.at(j).size();
            if (chars > 0 && chars + c > kMaxChars)
                break;
            chars += c;
            ++j;
        }
        ranges << qMakePair(i, j - i);
        i = j;
    }
    return ranges;
}

QString buildPrompt(const QString &keywords, const QStringList &lines, int from, int count)
{
    QString body;
    for (int i = 0; i < count; ++i)
        body += lines.at(from + i) + QLatin1Char('\n');

    QString p;
    if (!keywords.trimmed().isEmpty()) {
        p = QStringLiteral(
                "你是课堂视频断点标注助手。根据用户给定的关键词，从下面的视频字幕中找出"
                "“与这些主题明显相关”的内容段落，作为可跳转的断点。\n"
                "关键词：%1\n"
                "字幕按行给出（带时间，行号是全局编号）：\n%2"
                "规则：\n"
                "1. 在每处“开始讲一个新的相关主题”的起始行输出：行号. 主题关键词；\n"
                "2. 一段只取起始行号，同主题的连续内容合并成一段不要拆碎；\n"
                "3. 只输出与关键词相关的段落；整段都不相关就只输出一行：无；\n"
                "4. 行号必须照抄输入字幕中该行开头的真实编号，禁止重新编号成 1、2、3…，\n"
                "   并且按输入顺序递增；整行不超过 30 字，禁止解释、括号注释、句子复述。")
            .arg(keywords.trimmed(), body);
    } else {
        p = QStringLiteral(
                "你是课堂视频断点标注助手。下面是一段课堂视频的字幕，请按主题把它切成若干段，"
                "方便复习时跳转。\n"
                "字幕按行给出（带时间，行号是全局编号）：\n%1"
                "规则：\n"
                "1. 每处“新主题段”的起始行输出：行号. 主题关键词；\n"
                "2. 每一段只取起始行号，相邻同主题内容合并不要拆碎；\n"
                "3. 整段只有一个主题就只输出：1. 主题关键词；\n"
                "4. 行号必须照抄输入字幕中该行开头的真实编号，禁止重新编号成 1、2、3…，\n"
                "   并且按输入顺序递增；整行不超过 30 字，禁止解释、括号注释、句子复述。")
            .arg(body);
    }
    return p;
}

bool isNoMatch(const QString &label)
{
    const QString t = label.trimmed();
    if (t.isEmpty() || t == QLatin1String("无") || t == QLatin1String("没有")
        || t.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0)
        return true;
    return t.startsWith(QStringLiteral("无")) || t.startsWith(QStringLiteral("没有"))
           || t.startsWith(QStringLiteral("未找到"));
}

} // namespace

AiClipDetector::AiClipDetector(QObject *parent)
    : QObject(parent)
{
    m_cli = LlmUtils::locateLlamaCli();
    // 断点识别需要较强的“主题切分”能力，实测 1.5B 不可靠，用总结模型(默认 3B，可切 7B)
    m_model = LlmUtils::locateGguf(AppSettings::summaryModelPath(),
                                   QStringList{QStringLiteral("3b"), QStringLiteral("7b"),
                                               QStringLiteral("8b"), QStringLiteral("14b"),
                                               QStringLiteral("4b")},
                                   QStringList{QStringLiteral("1.5b")});
    if (available())
        Logger::instance().info(QStringLiteral("AI 断点识别：已就绪(%1 + %2)")
                                    .arg(QFileInfo(m_cli).fileName(),
                                         QFileInfo(m_model).fileName()));
    else
        Logger::instance().info(QStringLiteral("AI 断点识别：未找到 llama-cli/7B 模型，回退字面检测"));
}

AiClipDetector::~AiClipDetector()
{
    stop();
}

bool AiClipDetector::available() const
{
    return !m_cli.isEmpty() && QFileInfo::exists(m_cli) && !m_model.isEmpty()
           && QFileInfo::exists(m_model);
}

void AiClipDetector::detectAsync(const QString &videoPath,
                                 const QVector<Subtitle::Cue> &cues,
                                 const QString &keywords)
{
    if (videoPath.isEmpty() || cues.isEmpty())
        return;
    if (!available()) {
        emit failed(videoPath, QStringLiteral("未找到 llama-cli / 校对模型，无法 AI 识别断点"));
        return;
    }
    Job job;
    job.path = videoPath;
    job.keywords = keywords;
    job.cues = cues;
    job.chunkRanges = buildChunks(buildLines(cues));
    m_queue.append(job);
    processQueue();
}

void AiClipDetector::stop()
{
    ++m_generation;
    m_queue.clear();
    m_busy = false;
    // 不要在 GUI 线程碰 worker 正在 waitForReadyRead 的 QProcess（跨线程竞态，实测 ntdll 0xc000000d 崩溃）：
    // 代次已 ++，worker 循环检测到后会自行 kill 并退出；此处只需释放成员引用
    m_proc.reset();
}

void AiClipDetector::processQueue()
{
    if (m_busy || m_queue.isEmpty())
        return;
    m_busy = true;
    const Job job = m_queue.takeFirst();
    const int gen = m_generation.load();
    auto ctx = std::make_shared<Ctx>();
    emit stateChanged(QStringLiteral("AI 断点识别中（%1 块）…").arg(job.chunkRanges.size()));
    runNextChunk(gen, job, buildLines(job.cues), 0, ctx);
}

void AiClipDetector::runNextChunk(int gen, const Job &job, const QStringList &lines, int chunk,
                                  const std::shared_ptr<Ctx> &ctx)
{
    if (gen != m_generation.load())
        return; // stop() 作废
    if (chunk >= job.chunkRanges.size()) {
        finishJob(gen, job, ctx);
        return;
    }
    const int from = job.chunkRanges.at(chunk).first;
    const int count = job.chunkRanges.at(chunk).second;
    const int maxNew = qBound(256, count * 3, 1024);
    const QString prompt = buildPrompt(job.keywords, lines, from, count);
    const QString cli = m_cli, model = m_model;
    const int genBase = from + 1; // 本块第一个全局行号

    auto proc = std::make_shared<QProcess>();
    m_proc = proc;
    proc->setProgram(cli);
    proc->setArguments({QStringLiteral("-m"), model,
                        QStringLiteral("--temp"), QStringLiteral("0.2"),
                        QStringLiteral("-c"), QStringLiteral("4096"),
                        QStringLiteral("-n"), QString::number(maxNew),
                        QStringLiteral("--no-display-prompt"),
                        QStringLiteral("-st"),
                        QStringLiteral("-p"), prompt});
    emit stateChanged(QStringLiteral("AI 断点识别：第 %1/%2 块…")
                          .arg(chunk + 1)
                          .arg(job.chunkRanges.size()));
    QtConcurrent::run([this, proc, gen, job, lines, chunk, ctx, genBase]() {
        proc->start();
        if (!proc->waitForStarted(30000)) {
            QMetaObject::invokeMethod(
                this,
                [this, gen, job]() { abortJob(gen, job); },
                Qt::QueuedConnection);
            return;
        }
        QByteArray out;
        while (proc->state() == QProcess::Running) {
            if (gen != m_generation.load()) {
                proc->kill();
                proc->waitForFinished(3000);
                return;
            }
            if (proc->waitForReadyRead(200))
                out += proc->readAllStandardOutput();
            else
                proc->readAllStandardError();
        }
        out += proc->readAllStandardOutput();
        const bool norm = proc->exitStatus() == QProcess::NormalExit && proc->exitCode() == 0;
        if (!norm) {
            QMetaObject::invokeMethod(
                this,
                [this, gen, job]() { abortJob(gen, job); },
                Qt::QueuedConnection);
            return;
        }
        const QHash<int, QString> map = LlmUtils::parseNumberedLineMap(QString::fromUtf8(out));
        QMetaObject::invokeMethod(this,
                                  [this, gen, job, lines, chunk, ctx, map, genBase]() {
                                      if (gen != m_generation.load())
                                          return;
                                      // 只接受本块范围内的全局行号，滤掉"无"
                                      for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
                                          const int lineNo = it.key();
                                          if (lineNo < genBase || lineNo >= genBase + job.chunkRanges.at(chunk).second)
                                              continue;
                                          const QString label = it.value();
                                          if (isNoMatch(label))
                                              continue;
                                          const int idx = lineNo - 1;
                                          if (idx < 0 || idx >= job.cues.size())
                                              continue;
                                          ctx->boundaries
                                              << qMakePair(job.cues.at(idx).start, label);
                                      }
                                      runNextChunk(gen, job, lines, chunk + 1, ctx);
                                  },
                                  Qt::QueuedConnection);
    });
}

void AiClipDetector::abortJob(int gen, const Job &job)
{
    if (gen != m_generation.load())
        return;
    m_busy = false;
    m_proc.reset();
    emit failed(job.path, QStringLiteral(
                              "AI 断点识别失败：本地模型(7B)未能加载/运行（可能内存不足，请关闭其他程序后重试）"));
    processQueue(); // 继续队列里其余任务
}

void AiClipDetector::finishJob(int gen, const Job &job, const std::shared_ptr<Ctx> &ctx)
{
    if (gen != m_generation.load())
        return;
    m_busy = false;
    m_proc.reset();
    // 合并去重：按时间排序；与前一个保留断点间隔 <18s 就近者去重；最多保留 40 个
    std::sort(ctx->boundaries.begin(), ctx->boundaries.end(),
              [](const QPair<qint64, QString> &a, const QPair<qint64, QString> &b) {
                  return a.first < b.first;
              });
    QVector<QPair<qint64, QString>> merged;
    for (const auto &b : ctx->boundaries) {
        if (merged.isEmpty() || b.first - merged.last().first >= 18000)
            merged << b;
        if (merged.size() >= 40)
            break;
    }
    emit finished(job.path, merged);
    processQueue(); // 继续下一批任务
}