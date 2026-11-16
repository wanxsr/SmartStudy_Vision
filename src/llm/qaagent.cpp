#include "qaagent.h"

#include "documentstore.h"
#include "framegrabber.h"
#include "llmutils.h"
#include "logger.h"
#include "mediautils.h"
#include "pdfaligner.h"
#include "pdfdocstore.h"
#include "settingsdialog.h"
#include "subtitlestore.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QNetworkReply>
#include <QPair>
#include <QRegularExpression>
#include <QTimer>
#include <QSet>
#include <QtConcurrent>
#include <algorithm>
#include <memory>
#include <utility>

namespace {

constexpr int kTranscriptBudget = 4000;    // 检索命中的字幕选段字符预算
constexpr int kPositionBudget = 1200;      // 当前播放位置附近的字幕字符预算
constexpr int kHandoutBudget = 2500;       // 讲义/论文命中选段字符预算
constexpr int kMaxHandoutPages = 8;        // 参与材料的讲义页数上限（按命中词数优先）
constexpr qint64 kContextWindowMs = 60000; // 命中点/播放位置前后各取多大时间窗
constexpr int kMaxTerms = 12;              // 参与检索的词数上限（切词后多为短词，放宽些）
constexpr int kMaxHitAnchors = 16;         // 参与展开的命中锚点数上限（按命中词数优先）
constexpr int kPartialIntervalMs = 150;    // 流式增量节流

// 提炼多路任务：超长视频字幕分块通览 + 画面视觉识别并行，全部完成后按时间合并。
constexpr int kExtractChunkBudget = 12000; // 每段字幕材料的字符预算（实测单请求安全量）
constexpr int kExtractConcurrency = 3;     // 提炼多路并发上限（云端实测 3 并发无 429）
constexpr int kScanMaxFrames = 50;         // 单次扫帧采样总数上限（50 帧 = 最多 10 批视觉请求）
constexpr int kScanBatchFrames = 5;        // 每批视觉请求的图片数（glm-4v-flash 上限 5 张/请求，
                                           // 实测 8 张整批 HTTP 400"输入图片数量超过限制"）
constexpr int kScanFrameWidth = 720;       // 扫帧宽度（板书/幻灯片文字要可读）
constexpr qint64 kScanMinIntervalMs = 10000; // 采样间隔下限（短视频保底采样密度）
constexpr qint64 kScanNotesCacheTolMs = 2000; // 笔记缓存有效的覆盖时长容差

// 提炼类问题（"提炼一下全片的各道题/知识点"）：要求罗列全片满足某类特征的条目。
// 这类问题词面检索打捞不全（题目未必含提问里的词），需要全片字幕通览（extract 模式）。
bool isExtractionQuestion(const QString &question)
{
    static const QRegularExpression re(QStringLiteral("提炼|归纳|梳理|罗列|列出|盘点"));
    return question.contains(re);
}

} // namespace

// ---- 问句切检索词（QaTerms，实现与 qaagent.h 声明一致，自测从源码抽取本组函数）----

namespace {

// 标点/空白（问句粗切）
const QRegularExpression &termSepRegex()
{
    static const QRegularExpression sep(
        QStringLiteral("[\\s，。？！、：；,.?!:;()（）\\[\\]【】\"'…]+"));
    return sep;
}

// 功能词表（切分用；多字词在前，QRegularExpression 交替按出现序匹配）：
//   疑问词/指代词（"这里/现在"类指代由检索层的播放位置上下文承接）
//   虚词/口语动词——把"讲一下快速排序的实现"切成 [快速排序/实现] 这样的内容词
const QRegularExpression &termStopRegex()
{
    static const QRegularExpression stop(
        QStringLiteral("(为什么|怎么样|是不是|有没有|什么|怎么|怎样|如何|为啥|哪些|哪个|"
                       "哪里|多少|这个|那个|这些|那些|这里|这段|现在|当前|刚才|"
                       "介绍|解释|说明|总结|比较|对比|举例|讲解|讲讲|说说|告诉|了解|"
                       "学习|实现|编写|复习|回顾|请问|帮我|一下|还是|以及|或者|关于|"
                       "对于|还有|老师|视频|课件|课程|"
                       "的|了|是|吗|呢|吧|啊|嘛|哦|和|与|跟|或|及|对|请|讲|说|看|写|"
                       "教|这|那|都|也|再|又|才|就|要|会|能)"));
    return stop;
}

} // namespace

// 严格版：标点切分 → 功能词二次切分，只留 ≥2 字内容词（检索材料组选用）
QStringList QaTerms::splitTerms(const QString &question)
{
    QStringList out;
    const auto push = [&out](const QString &s) {
        const QString t = s.trimmed();
        if (t.size() >= 2 && !out.contains(t))
            out << t;
    };
    for (const QString &part : question.split(termSepRegex(), Qt::SkipEmptyParts)) {
        for (const QString &frag : part.split(termStopRegex(), Qt::SkipEmptyParts))
            push(frag);
        if (out.size() >= kMaxTerms)
            break;
    }
    if (out.isEmpty()) {
        // 全被功能词切光（如"讲了啥"）：回退标点切分，保证至少有词可匹配
        for (const QString &t : question.split(termSepRegex(), Qt::SkipEmptyParts)) {
            push(t);
            if (out.size() >= kMaxTerms)
                break;
        }
    }
    return out;
}

// 宽松版（字幕搜索回退用）：字面整词搜不到时把关键词拆开再搜。与 splitTerms 的
// 差别：保留单字内容词——学科主体常常就是单字（"栈的应用"的"栈"），严格版丢掉
// 就真的搜不到了。调用方传入的已是剥掉搜索动词的关键词。
QStringList QaTerms::splitSearchTerms(const QString &text)
{
    QStringList out;
    const auto push = [&out](const QString &s) {
        const QString t = s.trimmed();
        if (!t.isEmpty() && !out.contains(t))
            out << t;
    };
    for (const QString &part : text.split(termSepRegex(), Qt::SkipEmptyParts))
        for (const QString &frag : part.split(termStopRegex(), Qt::SkipEmptyParts))
            push(frag);
    return out;
}

// ---- 提炼分块/解析/合并（QaExtract，自测从源码抽取本组函数）----
// 超长视频（1 小时以上）的全片字幕单请求塞不下（12000 字截断会丢后半段），
// 改为按预算分块逐段提炼；画面采样批次的视觉输出同样按 "[时间] 内容" 行返回，
// 最后按时间排序合并成一份成稿。

namespace {

// 提炼条目的时间格式：不足 1 小时为 M:SS（分钟不补零，与 LlmUtils::formatDuration 的
// 补零 MM:SS 略有差异；解析端 parseTimedItems 两种都认）。单独实现是为了让本组
// 纯函数自包含——自测 harness 只抽取 qaagent.cpp 一个文件编译，不带 llmutils
QString qaHms(qint64 totalSeconds)
{
    const qint64 h = totalSeconds / 3600;
    const qint64 m = (totalSeconds % 3600) / 60;
    const qint64 s = totalSeconds % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QChar('0'));
}

// 条目行：行首 [MM:SS]/[H:MM:SS]，兼容全角【】与时间戳前的列表编号（"1. [12:30] …"）
const QRegularExpression &timedLineRegex()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(?:\\d{1,3}[.、)）]\\s*)?[\\[\\【]\\s*(\\d{1,2}):(\\d{1,2})(?::(\\d{1,2}))?\\s*[\\]\\】]\\s*(.*)$"));
    return re;
}

// 去重用的文本归一：只留字母/数字/汉字（忽略空白与标点——"第1题：求极限"与
// "第1题 求极限"、全半角差异视为同一条）
QString normalizeItemText(const QString &text)
{
    QString out;
    for (const QChar &c : text) {
        if (c.isLetterOrNumber())
            out += c;
    }
    return out.toLower();
}

} // namespace

QVector<QString> QaExtract::splitTranscriptChunks(const QVector<Subtitle::Cue> &cues, int budget)
{
    QVector<QString> chunks;
    if (cues.isEmpty() || budget <= 0)
        return chunks;
    QString cur;
    for (const Subtitle::Cue &c : cues) {
        const QString line = QStringLiteral("[%1] %2\n").arg(qaHms(c.start / 1000), c.text);
        if (!cur.isEmpty() && cur.size() + line.size() > budget) {
            chunks << cur;
            cur.clear();
        }
        cur += line; // 单句超预算也随当前段收尾后自成一段（劈开句子比超预算更糟）
    }
    if (!cur.isEmpty())
        chunks << cur;
    return chunks;
}

QVector<QPair<qint64, QString>> QaExtract::parseTimedItems(const QString &text)
{
    QVector<QPair<qint64, QString>> items;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const auto m = timedLineRegex().match(line);
        if (!m.hasMatch())
            continue; // 无时间戳的行（说明文/编号噪音）不是条目
        const qint64 part1 = m.captured(1).toLongLong();
        const qint64 part2 = m.captured(2).toLongLong();
        const bool hasHours = !m.captured(3).isEmpty(); // 三段式才是 时:分:秒；两段式是 分:秒
        const qint64 ms = hasHours ? (part1 * 3600000 + part2 * 60000
                                      + m.captured(3).toLongLong() * 1000)
                                   : (part1 * 60000 + part2 * 1000);
        const QString body = m.captured(4).trimmed();
        if (body.isEmpty())
            continue;
        items.append({ ms, body });
    }
    return items;
}

QString QaExtract::mergeTimedItems(const QVector<QString> &outputs)
{
    QVector<QPair<qint64, QString>> items;
    for (const QString &out : outputs) {
        const auto part = parseTimedItems(out);
        for (const auto &it : part)
            items.append(it);
    }
    if (items.isEmpty()) {
        // 全无条目：模型的"材料不足"等说明要能到达用户，回传第一份非空原文。
        // 「（本段无）」是分段提示词的占位符不是内容——全被它占满时返回空，
        // 让调用方走"提炼没有产出内容"的明确报错，而不是把占位符当答案。
        for (const QString &out : outputs) {
            const QString t = out.trimmed();
            if (!t.isEmpty() && t != QStringLiteral("（本段无）"))
                return t;
        }
        return QString();
    }
    std::stable_sort(items.begin(), items.end(),
                     [](const QPair<qint64, QString> &a, const QPair<qint64, QString> &b) {
                         return a.first < b.first;
                     });
    // 同文去重（全片范围，保留最早一条）：提炼清单里同一条目出现多次从不是用户要的。
    // 典型来源是常驻板书——标题挂在画面上几分钟，每张采样帧都会被视觉批次报告一次，
    // ±5s 窗口挡不住 20s+ 的间隔（实测"规则物体质心"重复 5 次）。时间取首次出现，
    // 字幕与画面批次对同一处内容的重复报道也一并被收敛。
    QVector<QPair<qint64, QString>> accepted;
    QSet<QString> seenNorms;
    for (const auto &it : items) { // items 已按时间稳定排序：先到先留
        const QString norm = normalizeItemText(it.second);
        if (norm.isEmpty())
            continue; // 纯符号/空文本条目不进清单
        if (!seenNorms.contains(norm)) {
            seenNorms.insert(norm);
            accepted.append(it);
        }
    }
    QString out;
    for (const auto &it : accepted)
        out += QStringLiteral("[%1] %2\n").arg(qaHms(it.first / 1000), it.second);
    return out.trimmed();
}

// ---- 视觉扫帧采样（QaScan）----

QVector<qint64> QaScan::sampleTimestamps(qint64 horizonMs, int maxFrames, qint64 minIntervalMs)
{
    QVector<qint64> stamps;
    if (horizonMs <= 0 || maxFrames <= 0 || minIntervalMs <= 0)
        return stamps;
    const qint64 interval = qMax(minIntervalMs, (horizonMs + maxFrames - 1) / maxFrames);
    const int count = static_cast<int>(qMin<qint64>(maxFrames, horizonMs / interval));
    stamps.reserve(count);
    for (int i = 0; i < count; ++i)
        stamps.append(interval / 2 + qint64(i) * interval); // 每窗中点：避开片段切换边界
    return stamps;
}

QaAgent::QaAgent(QObject *parent)
    : QObject(parent)
{
}

QaAgent::~QaAgent()
{
    stop();
}

bool QaAgent::available() const
{
    return !AppSettings::llmApiKey().isEmpty();
}

void QaAgent::stop()
{
    ++*m_generation;
    if (m_reply) {
        LlmUtils::cancelReply(m_reply); // finished 回调里由 LlmUtils deleteLater；abort 后回调不触发
        m_reply = nullptr;
    }
    for (QNetworkReply *r : std::as_const(m_replies))
        LlmUtils::cancelReply(r); // 多路提炼的在途请求一并中止
    m_replies.clear();
    if (m_scanWatcher) {
        m_scanWatcher->deleteLater(); // 抓帧继续在池里跑完，结果经代次守卫丢弃
        m_scanWatcher = nullptr;
    }
    m_busy = false;
}

// 本地检索：当前播放位置附近字幕（指代性问题）+ 字幕词面命中时间窗（多词命中优先）
// + 知识点库（跨视频索引）+ 本视频知识卡片。
QString QaAgent::retrieve(const QString &videoPath, const QStringList &terms,
                          qint64 positionMs) const
{
    QString material;
    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(videoPath);
    QSet<qint64> takenStarts; // 位置段已收录的 cue（词面选段不重复收）

    // 1) 当前播放位置附近（±60s）："这里/现在/这段在讲什么"类指代问题的依据
    if (positionMs > 0 && !cues.isEmpty()) {
        QString near;
        for (const Subtitle::Cue &c : cues) {
            if (qAbs(c.start - positionMs) > kContextWindowMs)
                continue;
            const QString line =
                QStringLiteral("[%1] %2\n").arg(LlmUtils::formatDuration(c.start / 1000), c.text);
            if (near.size() + line.size() > kPositionBudget)
                break;
            near += line;
            takenStarts.insert(c.start);
        }
        if (!near.isEmpty())
            material += QStringLiteral(
                            "当前播放位置附近的字幕（用户说的「这里/现在/这段」通常指这里）：\n%1\n")
                            .arg(near);
    }

    // 2) 字幕词面命中：每条 cue 统计命中不同检索词的个数（命中越多越相关）；
    //    时间窗按命中数优先展开（旧实现恒取最早的命中，多词命中的后段会被预算挤掉）
    if (!terms.isEmpty() && !cues.isEmpty()) {
        QVector<QPair<qint64, int>> hits; // (cue.start, 命中词数)
        for (const Subtitle::Cue &c : cues) {
            int w = 0;
            for (const QString &t : terms) {
                if (c.text.contains(t, Qt::CaseInsensitive))
                    ++w;
            }
            if (w > 0)
                hits.append({ c.start, w });
        }
        if (!hits.isEmpty()) {
            // 命中数降序（稳定排序：同分保持时间先后），取前 K 个锚点展开 ±60s 窗
            std::stable_sort(hits.begin(), hits.end(),
                             [](const QPair<qint64, int> &a, const QPair<qint64, int> &b) {
                                 return a.second > b.second;
                             });
            QVector<qint64> anchors;
            for (const auto &h : hits) {
                anchors << h.first;
                if (anchors.size() >= kMaxHitAnchors)
                    break;
            }
            // 按锚点优先级（命中词数）依次展开窗口：预算先喂给最相关的段落——
            // 若按时间序展开，开头处的低分命中会把 4000 字预算吃光，
            // 排在后面的多词命中窗口反而拿不到材料。收录完按时间排序回喂模型。
            QString transcript;
            int transcriptBudgetLeft = kTranscriptBudget;
            QVector<QPair<qint64, QString>> picked;
            for (qint64 t : anchors) {
                for (const Subtitle::Cue &c : cues) {
                    if (qAbs(c.start - t) > kContextWindowMs)
                        continue;
                    if (takenStarts.contains(c.start))
                        continue;
                    const QString line =
                        QStringLiteral("[%1] %2\n").arg(LlmUtils::formatDuration(c.start / 1000), c.text);
                    if (line.size() > transcriptBudgetLeft)
                        continue; // 这句放不下：跳过，剩余预算留给后面更短的句子
                    transcriptBudgetLeft -= line.size();
                    picked.append({ c.start, line });
                    takenStarts.insert(c.start);
                }
            }
            std::sort(picked.begin(), picked.end(),
                      [](const QPair<qint64, QString> &a, const QPair<qint64, QString> &b) {
                          return a.first < b.first;
                      });
            for (const auto &p : picked)
                transcript += p.second;
            if (!transcript.isEmpty())
                material += QStringLiteral("相关字幕选段：\n%1\n").arg(transcript);
        }
    }

    // 双层架构（2026-11-13）：知识点/卡片中间容器撤出检索面——材料=字幕两源 + 讲义页
    //（retrieveHandouts），加上 documents 知识文档词面命中（新第三源）。
    material += retrieveHandouts(videoPath, terms);
    material += retrieveDocuments(videoPath, terms);
    return material;
}

// 知识文档检索（documents 表词面命中）：标题或正文含任一检索词即收录（title 优先）。
// 行格式 "[类型·标题] 正文前 N 字"——知识文档是 Agent 产出的正式知识（总结/对比/
// 文献点评等），作为答疑材料比旧"卡片/知识点"更完整且无重复中间层。
QString QaAgent::retrieveDocuments(const QString &videoPath, const QStringList &terms) const
{
    if (terms.isEmpty())
        return QString();
    QStringList lines;
    for (const KnowledgeDocument &d : DocumentStore::instance().allDocuments()) {
        // 只取挂靠当前视频（或无挂靠的全局文献类）文档，防止跨视频材料串台
        const bool bound = d.sourcePath == videoPath;
        const bool globalLit = d.sourcePath.isEmpty()
                               && (d.type == QStringLiteral("literature")
                                   || d.type == QStringLiteral("comparison"));
        if (!bound && !globalLit)
            continue;
        int score = 0;
        for (const QString &t : terms) {
            if (d.title.contains(t, Qt::CaseInsensitive))
                score += 2;
            if (d.bodyMd.contains(t, Qt::CaseInsensitive))
                ++score;
        }
        if (score <= 0)
            continue;
        lines << QStringLiteral("- [%1] %2（命中权重 %3）")
                     .arg(typeLabelOf(d.type), d.title, QString::number(score));
        if (lines.size() >= 6)
            break;
    }
    if (lines.isEmpty())
        return QString();
    return QStringLiteral("相关知识文档（全文可在知识库查看）：\n%1\n")
        .arg(lines.join(QStringLiteral("\n")));
}

QString QaAgent::typeLabelOf(const QString &type) const
{
    if (type == QLatin1String("summary"))
        return QStringLiteral("总结");
    if (type == QLatin1String("literature"))
        return QStringLiteral("文献点评");
    if (type == QLatin1String("comparison"))
        return QStringLiteral("对比");
    if (type == QLatin1String("qa_note"))
        return QStringLiteral("问答笔记");
    if (type == QLatin1String("card"))
        return QStringLiteral("知识卡片");
    return type;
}

// 讲义/论文检索（第三材料源）：关联 PDF 的逐页文本词面命中，行格式 "[文件名·页 N] 文本"。
// ASCII 词走词边界匹配（论文英文词多，子串匹配噪声大——与 PdfAlign::termHitCount 同口径），
// CJK 走 contains。命中页按词种数优先、预算内取前 K 页，按文档+页序回喂
// （模型引用页码与文档顺序一致）。答案引用讲义内容时句末标 [页 N]——由
// 主窗口 linkifyAnswer 统一转成可点链接。
QString QaAgent::retrieveHandouts(const QString &videoPath, const QStringList &terms) const
{
    if (terms.isEmpty())
        return QString();
    const QStringList pdfs = PdfDocStore::instance().pdfsForVideo(videoPath);
    if (pdfs.isEmpty())
        return QString();
    struct HandoutHit
    {
        int score = 0;
        int page = 0;
        QString name;
        QString text;
    };
    QVector<HandoutHit> hits;
    for (const QString &pdf : pdfs) {
        const QString name = QFileInfo(pdf).completeBaseName();
        for (const PdfPageText &p : PdfDocStore::instance().pagesFor(pdf)) {
            if (p.text.trimmed().isEmpty())
                continue; // 扫描页未识别/空白页：无材料价值
            const int score = PdfAlign::termHitCount(p.text, terms);
            if (score > 0)
                hits.append({ score, p.page, name, p.text });
        }
    }
    if (hits.isEmpty())
        return QString();
    // 命中词数降序（稳定排序：同分保持文档/页顺序），预算内取前 K 页
    std::stable_sort(hits.begin(), hits.end(),
                     [](const HandoutHit &a, const HandoutHit &b) { return a.score > b.score; });
    QVector<HandoutHit> picked;
    int budget = kHandoutBudget;
    for (const HandoutHit &h : hits) {
        if (picked.size() >= kMaxHandoutPages)
            break;
        const QString line = QStringLiteral("[%1·页 %2] %3\n").arg(h.name).arg(h.page).arg(h.text);
        if (line.size() > budget)
            continue; // 放不下：留预算给后面更短的页
        budget -= line.size();
        picked.append(h);
    }
    if (picked.isEmpty())
        return QString();
    // 回喂按文档+页序整理
    std::stable_sort(picked.begin(), picked.end(), [](const HandoutHit &a, const HandoutHit &b) {
        return a.name == b.name ? a.page < b.page : a.name < b.name;
    });
    QString pickedText;
    for (const HandoutHit &h : picked)
        pickedText += QStringLiteral("[%1·页 %2] %3\n").arg(h.name).arg(h.page).arg(h.text);
    return QStringLiteral("相关讲义/论文选段（引用其中内容时句末标注 [页 N]，照抄行首页号）：\n%1\n")
        .arg(pickedText);
}


QString QaAgent::scanDirFor(const QString &video) const
{
    // 独立于答疑嵌图的缩略图缓存（grabAt 按秒命名不区分宽度，两路混用会互相
    // 喂错分辨率的图：嵌图要 480，视觉识别要 720）
    return FrameGrabber::thumbDirFor(video) + QStringLiteral("/scan");
}


void QaAgent::askAsync(const QString &videoPath, const QString &question, qint64 positionMs)
{
    if (videoPath.isEmpty() || question.trimmed().isEmpty())
        return;
    if (m_busy) {
        emit failed(videoPath, QStringLiteral("已有提问在回答中"));
        return;
    }
    if (!available()) {
        emit failed(videoPath, QStringLiteral(
                                   "答疑需要网络连接（在线 API）：请在「设置 → 在线 API」配置 Key"
                                   "，或检查网络后重试"));
        return;
    }
    m_busy = true;
    m_path = videoPath;
    m_question = question.trimmed();
    const int gen = ++*m_generation;

    // 单请求路径共用回调：流式增量节流、代次守卫、成员指针清理
    auto okGuard = [this, gen](const QString &out) {
        if (gen != m_generation->load())
            return;
        // reply 已由 LlmUtils 在 finished 里 deleteLater，必须清空成员指针：
        // 否则 ~QaAgent 的 stop() 会对悬垂指针 abort（use-after-free）
        m_reply = nullptr;
        m_busy = false;
        emit finished(m_path, m_question, out.trimmed());
    };
    auto failGuard = [this, gen](const QString &reason) {
        if (gen != m_generation->load())
            return;
        m_reply = nullptr;
        m_busy = false;
        emit failed(m_path, QStringLiteral("%1（请检查网络与 API Key）").arg(reason));
    };
    std::function<void(const QString &)> onDelta;
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    onDelta = [this, gen, clock](const QString &soFar) {
        if (gen != m_generation->load())
            return;
        if (clock->elapsed() < kPartialIntervalMs)
            return;
        clock->restart();
        emit partial(m_path, soFar);
    };
    const auto postSingle = [&](const QString &prompt) {
        LlmUtils::ChatParams params;
        params.maxNewTokens = 3072;
        params.temperature = 0.3;
        m_reply = LlmUtils::postChat(prompt, params, okGuard, failGuard, onDelta);
    };

    // ---- 普通答疑：词面检索选段，单请求流式（原路径不动）----
    if (!isExtractionQuestion(m_question)) {
        const QStringList terms = QaTerms::splitTerms(m_question);
        const QString material = retrieve(videoPath, terms, positionMs);
        if (material.isEmpty()) {
            // 空材料确定性短路：实测免费模型对"（该视频暂无字幕与卡片材料）"占位符
            // 经常视而不见——"什么是区块链"在质心课视频上编出一整段科普还配 3 个
            // 编造时间戳。问的词在材料里零命中/无材料时，本地直接如实回答，
            // 不给模型自由发挥的机会（也省一次 API）。
            const bool hasCues = !SubtitleStore::instance().cues(videoPath).isEmpty();
            const bool hasHandouts = !PdfDocStore::instance().pdfsForVideo(videoPath).isEmpty();
            const QString msg = (hasCues || hasHandouts)
                ? QStringLiteral("本视频的字幕、卡片与讲义材料里没有找到与问题相关的内容，"
                                 "无法依据材料回答。可以换个说法提问，"
                                 "或对当前播放位置问「现在这里在讲什么」。")
                : hasCues
                    ? QStringLiteral("该视频还没有讲义材料，字幕材料里也没找到相关内容；"
                                     "可以关联讲义/论文 PDF 后再问。")
                    : QStringLiteral("该视频还没有字幕或讲义材料，无法依据内容回答；"
                                     "等字幕识别完成或关联讲义 PDF 后再问即可。");
            m_busy = false;
            emit finished(m_path, m_question, msg);
            return;
        }
        emit stateChanged(QStringLiteral("正在检索并作答…"));
        postSingle(QStringLiteral(
            "你是网课答疑助手。请只依据下面的材料用中文回答用户问题；"
            "引用到材料中某处内容时，在句末标注该处的 [时:分:秒] 时间（照抄材料里的时间）。"
            "若引用了「相关讲义/论文选段」（[文件名·页 N] 行）里的内容，句末改标该行的 [页 N]"
            "（照抄行首页号，只写页号不带文件名）。\n"
            "材料里没有依据的内容不要编造；材料不足时如实说明。"
            "每个 [时:分:秒] 和 [页 N] 都必须逐字来自材料，禁止编造材料里不存在的时间或页号。"
            "若问题带「这里/现在/这段」等指代，优先依据「当前播放位置附近」的材料。"
            "回答要讲解全面、条理清晰：先直接回答，再分点展开（背景/原理/步骤/例证，"
            "按问题性质取用），材料里有相关内容就讲到位，不要为篇幅刻意精简；控制在 900 字内。\n\n%1\n"
            "用户问题：%2")
            .arg(material, m_question));
        return;
    }

    // ---- 提炼：全片字幕按预算分块逐段提炼 + 采样画面交视觉模型识别书面内容 ----
    // 旧实现单请求 12000 字截断（1 小时以上的课后半段条目全丢），且只认字幕文本
    // （板书/幻灯片上的题目找不到）。多路结果按时间离线合并成一份成稿后照常走
    // finished——主窗口的答疑嵌帧管线（finishQaAnswerWithFrames）无须改动。
    m_chunkMaterials.clear();
    m_textOutputs.clear();
    m_visionOutputs.clear();
    m_visionBatches.clear();
    m_textDone = m_textTotal = m_visionDone = m_visionTotal = 0;
    m_nextChunk = m_nextBatch = 0;
    m_textRetried.clear();
    m_batchRetried.clear();
    m_inFlight = 0;
    m_scanPending = false;
    m_scanHorizonMs = 0;
    if (m_scanWatcher) {
        m_scanWatcher->deleteLater();
        m_scanWatcher = nullptr;
    }

    const QVector<Subtitle::Cue> cues = SubtitleStore::instance().cues(videoPath);
    const QStringList terms = QaTerms::splitTerms(m_question);
    // 双层架构：aux 材料源=知识文档（documents）词面命中——替代旧知识点/卡片容器
    const QString aux = retrieveDocuments(videoPath, terms);
    m_chunkMaterials = QaExtract::splitTranscriptChunks(cues, kExtractChunkBudget);
    if (m_chunkMaterials.isEmpty() && aux.isEmpty()) {
        // 无字幕也无知识文档材料：诚实短路，不发无据请求（与普通答疑同款治理）。
        // 实测免费模型对"（该视频暂无材料）"占位符会凭空编造清单，
        // 提炼入口在此直接如实回答（也省一次 API）。
        m_busy = false;
        emit finished(m_path, m_question,
                      cues.isEmpty()
                          ? QStringLiteral("该视频还没有字幕材料，无法提炼；"
                                           "等字幕识别完成后再试即可。")
                          : QStringLiteral("该视频暂无可供提炼的字幕材料。"));
        return;
    }
    for (int i = 0; i < m_chunkMaterials.size(); ++i) {
        const QString head = m_chunkMaterials.size() > 1
            ? QStringLiteral("完整字幕（全片第 %1/%2 段，按时间顺序）：\n")
                  .arg(i + 1)
                  .arg(m_chunkMaterials.size())
            : QStringLiteral("完整字幕（按时间顺序，供通览提炼）：\n");
        // 知识文档是全片级材料，只随首段进一次提示词（逐段重复会诱导重复条目）
        m_chunkMaterials[i] = head + m_chunkMaterials.at(i) + (i == 0 ? aux : QString());
    }
    if (m_chunkMaterials.isEmpty() && !aux.isEmpty()) {
        // 无字幕但有知识文档：aux 作为单段材料，保证请求有据（旧实现会把它丢掉）。
        // 放在头循环之后：避免被再套一层「完整字幕」头并重复拼接 aux。
        m_chunkMaterials.append(QStringLiteral("知识文档材料：\n") + aux);
    }
    m_textTotal = m_chunkMaterials.size();

    // 视觉扫帧：板书/幻灯片上的书面内容字幕里没有。采样帧落磁盘缓存（同秒复用），
    // 同视频重复提炼若字幕覆盖未变则直接复用已识别的笔记（免重扫省十几秒）。
    qint64 horizon = 0;
    for (const Subtitle::Cue &c : cues)
        horizon = qMax(horizon, c.end);
    bool scanSettled = true; // 无需扫描（环境不可用/缓存命中）；扫描在途为 false
    if (!MediaUtils::findFfmpeg().isEmpty() && horizon > 0 && QFileInfo::exists(videoPath)) {
        const QFileInfo vf(videoPath);
        const auto cached = m_scanNotesCache.constFind(videoPath);
        if (cached != m_scanNotesCache.constEnd()
            && qAbs(cached->horizonMs - horizon) <= kScanNotesCacheTolMs
            && cached->fileSize == vf.size()
            && cached->fileMtime == vf.lastModified().toMSecsSinceEpoch()) {
            m_visionOutputs << cached->notes; // 缓存笔记视为一路已就绪的输出参与合并
        } else {
            scanSettled = false;
            m_scanHorizonMs = horizon;
            startFrameScan(horizon); // 完成后视觉批次落定并 startExtractJobs
        }
    }

    // 快路径：单段材料（可能带缓存画面笔记）→ 与旧版一致的流式单请求
    if (m_textTotal <= 1 && scanSettled) {
        QString material;
        if (m_textTotal == 1)
            material += m_chunkMaterials.first() + QLatin1Char('\n');
        if (!m_visionOutputs.isEmpty()) {
            material += QStringLiteral("画面里的书面内容（视觉识别自采样画面）：\n%1\n")
                            .arg(m_visionOutputs.first());
        }
        emit stateChanged(QStringLiteral("正在通览全片提炼…"));
        postSingle(QStringLiteral(
            "你是网课整理助手。请只依据下面的材料，把用户要求提炼的内容逐条整理出来：\n"
            "· 按时间顺序，每条一行，格式：[时:分:秒] 提炼文字（时间照抄材料里该处的，"
            "提炼不超过 30 字）。\n"
            "· 提炼是归纳不是摘抄：同一题/同一知识点的连续内容合并成一条，"
            "不要逐句罗列字幕原文；只列用户要求类别的条目，宁缺勿滥。\n"
            "· 只收材料里有依据的条目，不要编造；材料不足就如实说明收到多少条。\n\n%1\n"
            "用户要求：%2")
            .arg(material.isEmpty() ? QStringLiteral("（该视频暂无字幕与卡片材料）") : material,
                 m_question));
        return;
    }

    // 多路：字幕段立刻并行开跑，画面批次等抓帧就绪后加入（互不等待）。
    // 多路模式不流式——先给气泡一句占位说明，空光标挂一分钟会像卡死；
    // 成稿经 finishAgentMessage 整体替换，占位文字不会混进答案。
    emit partial(m_path,
                 QStringLiteral("（正在分块通览全片并识别画面书面内容，完成后一次性给出清单…）"));
    updateExtractStatus();
    startExtractJobs();
}

// 线程池抓采样帧（720 宽，scan 专属目录缓存）→ 按批次切好视觉请求入待跑队列。
// mapped 在全局线程池并行抓帧（每帧 ~0.2s，48 帧串行要 12s，并行 2~3s）。
void QaAgent::startFrameScan(qint64 horizonMs)
{
    m_scanPending = true;
    const QVector<qint64> stamps =
        QaScan::sampleTimestamps(horizonMs, kScanMaxFrames, kScanMinIntervalMs);
    const QString ff = MediaUtils::findFfmpeg();
    if (stamps.isEmpty() || ff.isEmpty()) {
        m_scanPending = false; // 扫不了：纯字幕分块提炼
        return;
    }
    emit stateChanged(QStringLiteral("正在采样画面…（%1 帧）").arg(stamps.size()));
    const int gen = m_generation->load();
    const QString video = m_path;
    const QString dir = scanDirFor(video);
    auto *watcher = new QFutureWatcher<QString>(this);
    m_scanWatcher = watcher;
    connect(watcher, &QFutureWatcher<QString>::finished, this,
            [this, watcher, gen, stamps]() {
                watcher->deleteLater();
                if (m_scanWatcher == watcher)
                    m_scanWatcher = nullptr;
                if (gen != m_generation->load() || !m_busy)
                    return; // 已被 stop()/新提问作废
                const QStringList jpgs = watcher->future().results(); // 与输入同序
                QVector<qint64> times;
                QStringList files;
                for (int i = 0; i < stamps.size() && i < jpgs.size(); ++i) {
                    if (!jpgs.at(i).isEmpty()) {
                        times << stamps.at(i);
                        files << jpgs.at(i);
                    }
                }
                m_scanPending = false;
                for (int i = 0; i < files.size(); i += kScanBatchFrames)
                    m_visionBatches.append({ times.mid(i, kScanBatchFrames),
                                             files.mid(i, kScanBatchFrames) });
                m_visionTotal = m_visionBatches.size();
                if (m_visionTotal == 0)
                    Logger::instance().warn(
                        QStringLiteral("画面采样全部失败，跳过视觉识别（纯字幕提炼）"));
                updateExtractStatus();
                startExtractJobs();
                maybeMergeAndFinish(); // 字幕已先跑完且扫描颗粒无收的情形
            });
    watcher->setFuture(QtConcurrent::mapped(
        stamps, [ff, video, dir, gen, genPtr = m_generation](qint64 ms) -> QString {
            // 按值捕获 shared_ptr（不是 this）：池线程只触碰计数器副本，QaAgent 先亡无 UAF
            if (gen != genPtr->load())
                return QString(); // 已作废：不再抓
            return FrameGrabber::grabAt(ff, video, ms, kScanFrameWidth, dir);
        }));
}

// 按并发上限发射待跑任务：字幕段优先（提炼主体先动），画面批次随后填满并发
void QaAgent::startExtractJobs()
{
    while (m_inFlight < kExtractConcurrency) {
        if (m_nextChunk < m_textTotal) {
            launchTextChunk(m_nextChunk++);
            continue;
        }
        if (m_nextBatch < m_visionBatches.size()) {
            launchVisionBatch(m_nextBatch++);
            continue;
        }
        break;
    }
}

void QaAgent::launchTextChunk(int chunkIndex)
{
    ++m_inFlight;
    const int gen = m_generation->load();
    const QString material = m_chunkMaterials.at(chunkIndex);
    QString prompt;
    if (m_textTotal > 1) {
        prompt = QStringLiteral(
            "你是网课整理助手。下面是全片字幕的第 %1/%2 段材料（按时间顺序）。"
            "请只依据材料，把用户要求提炼的内容逐条整理出来：\n"
            "· 每条一行，格式：[时:分:秒] 提炼文字（时间照抄材料里该处的，提炼不超过 30 字）。\n"
            "· 提炼是归纳不是摘抄：同一题/同一知识点的连续内容合并成一条，"
            "不要逐句罗列字幕原文；只列用户要求类别的条目，宁缺勿滥。\n"
            "· 只收本段材料里有依据的条目，不要编造；本段没有符合要求的内容就只输出：（本段无）。\n\n%3\n"
            "用户要求：%4")
            .arg(QString::number(chunkIndex + 1), QString::number(m_textTotal), material,
                 m_question);
    } else {
        // 单段（画面批次在途）：与快路径同提示词，产出走离线合并
        prompt = QStringLiteral(
            "你是网课整理助手。请只依据下面的材料，把用户要求提炼的内容逐条整理出来：\n"
            "· 按时间顺序，每条一行，格式：[时:分:秒] 提炼文字（时间照抄材料里该处的，"
            "提炼不超过 30 字）。\n"
            "· 提炼是归纳不是摘抄：同一题/同一知识点的连续内容合并成一条，"
            "不要逐句罗列字幕原文；只列用户要求类别的条目，宁缺勿滥。\n"
            "· 只收材料里有依据的条目，不要编造；材料不足就如实说明收到多少条。\n\n%1\n"
            "用户要求：%2")
            .arg(material, m_question);
    }
    LlmUtils::ChatParams params;
    params.queueIfBusy = true; // 云端并发闸：提炼链与总结并跑时排队而非连环 429
    params.maxNewTokens = 3072;
    params.temperature = 0.3;
    QNetworkReply *reply = LlmUtils::postChat(
        prompt, params,
        [this, gen](const QString &out) {
            if (gen == m_generation->load())
                onExtractJobDone(true, out, true, QString());
        },
        [this, gen, chunkIndex](const QString &reason) {
            if (gen != m_generation->load())
                return;
            if (tryRetryJob(true, chunkIndex, reason))
                return; // 已安排 15 秒后重发，不算失败
            onExtractJobDone(true, QString(), false, reason);
        },
        {}); // 多路合并模式不流式：分段增量拼进对话只会乱，成稿一次性返回
    if (reply) { // 并发闸排队时返回空：结果照常经回调送达
        m_replies.insert(reply);
        connect(reply, &QObject::destroyed, this, [this, reply]() { m_replies.remove(reply); });
    }
}

// 视觉批次：画面清单与图片按同一顺序进请求——模型靠清单把每张图对到时间
void QaAgent::launchVisionBatch(int batchIndex)
{
    const VisionBatch &batch = m_visionBatches.at(batchIndex);
    ++m_inFlight;
    const int gen = m_generation->load();
    QString list;
    for (int i = 0; i < batch.times.size(); ++i)
        list += QStringLiteral("画面%1 [%2]\n")
                    .arg(i + 1)
                    .arg(LlmUtils::formatDuration(batch.times.at(i) / 1000));
    const QString prompt = QStringLiteral(
        "你是网课画面识别助手。下面按顺序给出本视频采样出的 %1 张画面，"
        "每张画面的时间见画面清单。请识别画面里的板书/幻灯片/题目等**书面文字内容**：\n"
        "· 每条一行，格式：[时:分:秒] 书面内容（时间照抄画面清单里该张的时间，内容不超过 30 字）。\n"
        "· 画面里没有书面文字（人脸/空白/模糊）就跳过该张；不要编造；不要输出画面清单之外的时间。\n"
        "· 忽略水印、台标、进度条等界面装饰文字。\n"
        "· 多张画面是同一块常驻板书（标题/同一页幻灯片）时只输出一条，取该批最早的时刻。\n"
        "· 只保留与用户关注相关的书面内容；用户没有具体关注就保留教学关键内容（标题/题目/公式/图表名）。\n\n"
        "用户关注：%2\n画面清单：\n%3")
        .arg(batch.times.size())
        .arg(m_question, list);
    LlmUtils::ChatParams params;
    params.queueIfBusy = true; // 云端并发闸：提炼链与总结并跑时排队而非连环 429
    params.maxNewTokens = 1024;
    params.temperature = 0.2;
    params.model = AppSettings::llmApiVisionModel().isEmpty()
                       ? QStringLiteral("glm-4v-flash")
                       : AppSettings::llmApiVisionModel();
    QNetworkReply *reply = LlmUtils::postVisionChat(
        prompt, batch.jpgs, params,
        [this, gen](const QString &out) {
            if (gen == m_generation->load())
                onExtractJobDone(false, out, true, QString());
        },
        [this, gen, batchIndex](const QString &reason) {
            if (gen != m_generation->load())
                return;
            if (tryRetryJob(false, batchIndex, reason))
                return; // 已安排 15 秒后重发，不算失败
            onExtractJobDone(false, QString(), false, reason);
        },
        {});
    if (reply) { // 并发闸排队时返回空：结果照常经回调送达
        m_replies.insert(reply);
        connect(reply, &QObject::destroyed, this, [this, reply]() { m_replies.remove(reply); });
    }
}

// 限流（429）退避重试：免费 Key 在连续提问/多段并发时容易撞分钟级限频，
// 稍等重发即可成功——直接失败太亏。每任务最多重试一次，防限流期死循环。
bool QaAgent::tryRetryJob(bool isText, int index, const QString &reason)
{
    if (!reason.contains(QLatin1String("429")))
        return false;
    QSet<int> &seen = isText ? m_textRetried : m_batchRetried;
    if (seen.contains(index))
        return false;
    seen.insert(index);
    --m_inFlight; // 本次作废；延迟重发时 launch 里会重新 ++
    emit stateChanged(QStringLiteral("在线 API 触发限流（429），15 秒后自动重试一次…"));
    const int gen = m_generation->load();
    QTimer::singleShot(15000, this, [this, gen, isText, index]() {
        if (gen != m_generation->load() || !m_busy)
            return; // 已停止/新提问：不再重发
        fireRetryLater(isText, index, gen, 3000);
    });
    return true;
}

// 限流重发：并发闸已满就指数退避再等（防瞬时越过免费 Key 并发上限）；60s 封顶防饿死
void QaAgent::fireRetryLater(bool isText, int index, int gen, int delayMs)
{
    QTimer::singleShot(delayMs, this, [this, gen, isText, index, delayMs]() {
        if (gen != m_generation->load() || !m_busy)
            return;
        if (m_inFlight >= kExtractConcurrency && delayMs < 60000) {
            fireRetryLater(isText, index, gen, delayMs * 2);
            return;
        }
        if (isText)
            launchTextChunk(index);
        else if (index < m_visionBatches.size())
            launchVisionBatch(index);
    });
}

void QaAgent::onExtractJobDone(bool isText, const QString &out, bool ok, const QString &failReason)
{
    --m_inFlight;
    if (isText) {
        if (!ok) {
            // 字幕段是提炼主体：任何一段失败整体失败（半份清单不如明确报错）
            abortExtractJobs(failReason);
            return;
        }
        m_textOutputs << out;
        ++m_textDone;
    } else {
        // 画面批次是增强：失败/无产出只记日志，不拦整单
        ++m_visionDone;
        if (ok && !QaExtract::parseTimedItems(out).isEmpty()) {
            m_visionOutputs << out;
        } else if (ok) {
            Logger::instance().info(QStringLiteral("画面识别：本批采样无书面内容"));
        } else {
            Logger::instance().warn(QStringLiteral("画面识别批次失败，已跳过：%1").arg(failReason));
        }
    }
    updateExtractStatus();
    startExtractJobs();
    maybeMergeAndFinish();
}

// 字幕段失败 → 中止全部在途请求与抓帧，整体报错（stop() 语义之外的任务级失败）
void QaAgent::abortExtractJobs(const QString &reason)
{
    for (QNetworkReply *r : std::as_const(m_replies))
        LlmUtils::cancelReply(r);
    m_replies.clear();
    if (m_scanWatcher) {
        m_scanWatcher->deleteLater();
        m_scanWatcher = nullptr;
    }
    m_scanPending = false;
    m_busy = false;
    emit failed(m_path, QStringLiteral("%1（请检查网络与 API Key）").arg(reason));
}

void QaAgent::maybeMergeAndFinish()
{
    if (m_textDone < m_textTotal || m_scanPending || m_visionDone < m_visionTotal)
        return;
    // 画面笔记入缓存（同视频再次提炼免重扫；字幕覆盖变化或视频文件变动超容差自然失效）
    if (!m_visionOutputs.isEmpty() && m_scanHorizonMs > 0) {
        const QFileInfo vf(m_path);
        ScanCacheEntry entry;
        entry.horizonMs = m_scanHorizonMs;
        entry.fileSize = vf.size();
        entry.fileMtime = vf.lastModified().toMSecsSinceEpoch();
        entry.notes = m_visionOutputs.join(QLatin1Char('\n'));
        m_scanNotesCache.insert(m_path, entry);
    }
    const QString merged = QaExtract::mergeTimedItems(m_textOutputs + m_visionOutputs);
    m_busy = false;
    if (merged.isEmpty()) {
        emit failed(m_path,
                    QStringLiteral("提炼没有产出内容（材料不足或模型无响应），请稍后重试"));
        return;
    }
    emit finished(m_path, m_question, merged);
}

void QaAgent::updateExtractStatus()
{
    // 调用方全在多路路径（快路径有自己的状态文案，不会调到这里）
    QString s = QStringLiteral("正在通览全片提炼…（字幕 %1/%2").arg(m_textDone).arg(m_textTotal);
    if (m_scanPending)
        s += QStringLiteral("、画面采样中");
    else if (m_visionTotal > 0)
        s += QStringLiteral("、画面 %1/%2").arg(m_visionDone).arg(m_visionTotal);
    s += QStringLiteral("）");
    emit stateChanged(s);
}
