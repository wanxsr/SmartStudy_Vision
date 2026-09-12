#include "textpolisher.h"

#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"
#include "subtitlestore.h"

#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QtConcurrent>
#include <algorithm>

// ===== TextPolisher 实现 =====
// 每批字幕(一块)的校对 = 一次 llama-cli 单轮调用：提示词要求"只纠错不改写、行号一一对应"，
// 低温度(0.1)抑制发挥；输出按行号解析并与原文逐行对齐，行数不匹配则整批丢弃保留原文。
// 校对在 QtConcurrent 工作线程执行，同一时刻最多一个 llama 进程，作业按序排队；
// 调用方(主窗口)在整片识别完毕后把全片字幕分块逐块提交，排队串行后台修错。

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
        "3. 专有名词、英文、数字保持原样；\n"
        "4. 输出行数和顺序必须与输入完全一致，每行格式固定为：行号. 修正后文本；\n"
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

} // namespace

TextPolisher::TextPolisher(QObject *parent)
    : QObject(parent)
{
    m_cli = LlmUtils::locateLlamaCli();
    m_model = LlmUtils::locateGguf(AppSettings::polishModelPath(),
                                   QStringList{QStringLiteral("1.5b")});
    if (available())
        Logger::instance().info(QStringLiteral("AI 校对：已就绪(%1 + %2)")
                                    .arg(QFileInfo(m_cli).fileName(),
                                         QFileInfo(m_model).fileName()));
    else
        Logger::instance().info(QStringLiteral("AI 校对：未找到 llama-cli/GGUF 模型，暂不启用"));
}

TextPolisher::~TextPolisher()
{
    stop();
}

bool TextPolisher::available() const
{
    return !m_cli.isEmpty() && QFileInfo::exists(m_cli) && !m_model.isEmpty()
           && QFileInfo::exists(m_model);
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
        ++m_generation;
        m_busy = false;
        m_currentPath.clear();
        processQueue();
    }
}

void TextPolisher::stop()
{
    ++m_generation;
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
    const int gen = m_generation.load();
    const QString cli = m_cli, model = m_model;
    const QString prompt = buildPrompt(job.cues);
    const int expected = job.cues.size();
    const int maxTokens = qBound(512, expected * 80, 4096);

    // m_proc 共享指针：stop() 需要能杀掉在跑的进程
    auto proc = std::make_shared<QProcess>();
    m_proc = proc;
    proc->setProgram(cli);
    proc->setArguments({QStringLiteral("-m"), model,
                        QStringLiteral("--temp"), QStringLiteral("0.1"),
                        QStringLiteral("-c"), QStringLiteral("8192"),
                        QStringLiteral("-n"), QString::number(maxTokens),
                        QStringLiteral("--no-display-prompt"),
                        QStringLiteral("-st"), // 新版 llama-cli：单轮生成完即退出（缺省会进交互等 stdin）
                        QStringLiteral("-p"), prompt});
    QtConcurrent::run([this, proc, gen, job, expected]() {
        proc->start();
        if (!proc->waitForStarted(15000)) {
            QMetaObject::invokeMethod(this, [this, gen, job]() { finishJob(gen, job, {}); },
                                      Qt::QueuedConnection);
            return;
        }
        QByteArray out;
        while (proc->state() == QProcess::Running) {
            if (gen != m_generation.load()) { // stop() 已叫停：杀进程并放弃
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
        const QVector<QString> lines =
            LlmUtils::parseNumberedLines(QString::fromUtf8(out), expected);
        QMetaObject::invokeMethod(this,
                                  [this, gen, job, lines]() { finishJob(gen, job, lines); },
                                  Qt::QueuedConnection);
    });
}

void TextPolisher::finishJob(int gen, const Job &job, const QVector<QString> &lines)
{
    if (gen != m_generation.load())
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
                && editDistanceWithinLimit(cues.at(i).text, corr)) {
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
