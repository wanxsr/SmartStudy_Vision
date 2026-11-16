// 文献检索真实演示探针（离屏，真实网络 + 真实 API Key + 真实意图解析）：
//   Phase 1 意图解析：AgentRules::matchRule 真实现判定两句中文需求 → 打印 action/参数
//   Phase 2 查文献：S2/arXiv 真检索 → 组材料（与产品 dispatchFindPapers 同口径）→
//           云端 LLM 流式点评 → 成稿落 Markdown
//   Phase 3 对比：两篇 S2 匹配（arXiv 回退）→ LLM 对比表 → 成稿落 Markdown
// 产物：build/litdemo/01_文献检索演示.md / 02_文献对比演示.md
// QSettings org/app = ZhiYing/ZhiYing（只读真实 llm/apiKey，与主程序同源）；
// 本探针不触碰任何存储（无 history.db 写入）。
#include "knowledgeagent.h"
#include "literaturefinder.h"
#include "llmutils.h"
#include "settingsdialog.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QTimer>
#include <cstdio>
#include <memory>

static QString g_outDir;
static QTextStream *g_log = nullptr;

static void dump(const QString &line)
{
    std::printf("%s\n", line.toUtf8().constData());
    if (g_log)
        *g_log << line << "\n";
}

// 单发等待（回调式 → 同步；超时返回 false）
template <typename Arm>
static bool waitSignal(Arm &&arm, int timeoutMs)
{
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    bool fired = false;
    arm([&loop, &fired]() {
        fired = true;
        loop.quit();
    });
    guard.start(timeoutMs);
    loop.exec();
    return fired;
}

// 与产品 dispatchFindPapers 同口径的材料组装（保证演示即真实效果）
static QString buildFindMaterial(const QVector<PaperInfo> &papers, const QString &source)
{
    QString material = QStringLiteral("检索源：%1，共 %2 篇：\n\n")
                           .arg(source == QLatin1String("s2")
                                    ? QStringLiteral("Semantic Scholar")
                                    : QStringLiteral("arXiv（预印本元数据，无引用数）"),
                                QString::number(papers.size()));
    for (int i = 0; i < papers.size(); ++i) {
        const PaperInfo &p = papers.at(i);
        material += QStringLiteral(
                        "[论文%1] 标题：%2\n作者：%3\n年份：%4｜发表：%5｜被引：%6"
                        "｜高影响力引用：%7\n摘要：%8\n\n")
                        .arg(QString::number(i + 1), p.title,
                             p.authors.isEmpty() ? QStringLiteral("未知")
                                                 : p.authors.join(QStringLiteral("、")),
                             p.year > 0 ? QString::number(p.year) : QStringLiteral("未知"),
                             p.venue.isEmpty() ? QStringLiteral("未记录") : p.venue,
                             p.citationCount >= 0 ? QString::number(p.citationCount)
                                                  : QStringLiteral("无数据"),
                             p.influentialCount >= 0 ? QString::number(p.influentialCount)
                                                     : QStringLiteral("无数据"),
                             p.abstract.left(400));
    }
    return material;
}

static QString paperLine(const PaperInfo &p, int idx)
{
    return QStringLiteral("%1. 《%2》｜%3｜%4｜%5｜被引 %6")
        .arg(QString::number(idx), p.title,
             p.authors.isEmpty() ? QStringLiteral("作者未知")
                                 : (p.authors.size() <= 3
                                        ? p.authors.join(QStringLiteral("、"))
                                        : p.authors.mid(0, 3).join(QStringLiteral("、")) + " 等"),
             p.year > 0 ? QString::number(p.year) : QStringLiteral("年份未知"),
             p.venue.isEmpty() ? QStringLiteral("venue 未记录") : p.venue,
             p.citationCount >= 0 ? QString::number(p.citationCount) : QStringLiteral("无"));
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    // 与主程序同源配置（只读真实 Key；QSettings 不会写入未显式 set 的键）
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));

    g_outDir = QCoreApplication::applicationDirPath() + QStringLiteral("/litdemo");
    QDir().mkpath(g_outDir);
    QFile logFile(g_outDir + QStringLiteral("/演示日志.txt"));
    logFile.open(QIODevice::WriteOnly | QIODevice::Text);
    QTextStream logStream(&logFile);
        g_log = &logStream;

    dump(QStringLiteral("== AI 助手文献能力 真实演示 =="));
    dump(QStringLiteral("时间：%1").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss")));
    dump(QStringLiteral("模型：%1 ｜ 检索源：Semantic Scholar + arXiv（自动回退）")
             .arg(LlmUtils::onlineChatModel()));

    // ---------- Phase 1：意图解析（AgentRules 真实现，非模拟）----------
    dump(QStringLiteral("\n---------- Phase 1 · 意图解析（本地规则真实现） ----------"));
    struct IntentCase
    {
        const char *utterance;
    };
    const QString cases[] = {
        QStringLiteral("帮我查一下 transformer 相关的论文"),
        QStringLiteral("推荐几篇目标检测方向的文献"),
        QStringLiteral("对比 Attention Is All You Need 和 BERT 哪个更精良"),
        QStringLiteral("现在讲的这个是什么意思"), // 对照组：应被判定为答疑而非文献
    };
    for (const QString &u : cases) {
        const AgentCommand cmd = AgentRules::matchRule(u, QString());
        dump(QStringLiteral("用户说：「%1」").arg(u));
        dump(QStringLiteral("  → 意图：%1 ｜ 参数：keyword=「%2」 question=「%3」")
                 .arg(agentActionName(cmd.action), cmd.keyword, cmd.question));
    }

    // ---------- Phase 2：查文献（真检索 + 真 LLM 流式点评）----------
    dump(QStringLiteral("\n---------- Phase 2 · 查文献（真实检索 → LLM 点评） ----------"));
    LiteratureFinder finder;
    const QString query = QStringLiteral("transformer attention");
    QVector<PaperInfo> papers;
    QString findSource;
    bool ok = waitSignal(
        [&](const std::function<void()> &done) {
            QObject::connect(&finder, &LiteratureFinder::searchFinished,
                             [&](const QString &, const QVector<PaperInfo> &p, const QString &src) {
                                 papers = p;
                                 findSource = src;
                                 done();
                             });
            QObject::connect(&finder, &LiteratureFinder::failed, [&](const QString &r) {
                dump(QStringLiteral("检索失败：%1").arg(r));
                done();
            });
            finder.searchAsync(query, 8);
        },
        45000);
    if (!ok || papers.isEmpty()) {
        dump(QStringLiteral("检索未返回结果，演示中止"));
        return 1;
    }
    dump(QStringLiteral("检索「%1」→ %2 个结果（源：%3）").arg(query).arg(papers.size()).arg(findSource));
    for (int i = 0; i < papers.size(); ++i)
        dump(QStringLiteral("  ") + paperLine(papers.at(i), i + 1));

    QString findAnswer;
    bool findOk = false;
    {
        const QString material = buildFindMaterial(papers, findSource);
        LlmUtils::ChatParams params;
        params.maxNewTokens = 2048;
        params.temperature = 0.3;
        const QString prompt = QStringLiteral(
            "你是学术文献助手。以下是用户检索到的文献材料（含被引数等指标）。"
            "请只依据材料回答：面向网课学习者推荐最值得读的 3~5 篇，逐条说明理由"
            "（结合被引数、发表 venue、年份与摘要内容，用 [论文N] 编号引用）；"
            "禁止编造材料之外的文献或数据；材料不足时如实说明；控制在 600 字内。\n\n"
            "%1\n检索主题：%2")
            .arg(material, query);
        dump(QStringLiteral("\nLLM 流式点评中…"));
        findOk = waitSignal(
            [&](const std::function<void()> &done) {
                LlmUtils::postChat(
                    prompt, params,
                    [&](const QString &full) {
                        findAnswer = full;
                        done();
                    },
                    [&](const QString &err) {
                        dump(QStringLiteral("点评失败：%1").arg(err));
                        done();
                    },
                    [](const QString &) { /* 流式增量省略打印（演示稿记录全文） */ });
            },
            120000);
    }
    if (!findOk || findAnswer.isEmpty()) {
        dump(QStringLiteral("点评未完成，演示中止"));
        return 1;
    }
    dump(QStringLiteral("\n—— AI 点评成稿 ——"));
    dump(findAnswer);

    // ---------- Phase 3：对比文献（两篇匹配 → LLM 对比表）----------
    dump(QStringLiteral("\n---------- Phase 3 · 对比文献（S2 匹配 → LLM 对比表） ----------"));
    QVector<PaperInfo> pair;
    const QString titles[] = { QStringLiteral("Attention Is All You Need"),
                               QStringLiteral("BERT: Pre-training of Deep Bidirectional "
                                              "Transformers for Language Understanding") };
    bool pairOk = true;
    QString pairErr;
    for (const QString &t : titles) {
        PaperInfo p;
        QString reason;
        const bool got = waitSignal(
            [&](const std::function<void()> &done) {
                QObject::connect(&finder, &LiteratureFinder::lookupFinished,
                                 [&](const QString &, const PaperInfo &pp, const QString &r) {
                                     p = pp;
                                     reason = r;
                                     done();
                                 });
                finder.lookupAsync(t);
            },
            45000);
        if (!got || !reason.isEmpty() || p.title.isEmpty()) {
            pairOk = false;
            pairErr = reason;
            break;
        }
        pair.append(p);
        dump(QStringLiteral("  已匹配：《%1》｜%2｜被引 %3")
                 .arg(p.title, p.venue.isEmpty() ? QStringLiteral("venue 未记录") : p.venue,
                      p.citationCount >= 0 ? QString::number(p.citationCount)
                                           : QStringLiteral("无（预印本源）")));
    }
    QString compareAnswer;
    if (pairOk && pair.size() == 2) {
        auto describe = [](const PaperInfo &p, const QString &tag) {
            return QStringLiteral(
                       "[%1] 标题：%2\n作者：%3\n年份：%4｜发表：%5｜被引：%6"
                       "｜高影响力引用：%7\n摘要：%8\n")
                .arg(tag, p.title,
                     p.authors.isEmpty() ? QStringLiteral("未知")
                                         : p.authors.join(QStringLiteral("、")),
                     p.year > 0 ? QString::number(p.year) : QStringLiteral("未知"),
                     p.venue.isEmpty() ? QStringLiteral("未记录") : p.venue,
                     p.citationCount >= 0 ? QString::number(p.citationCount)
                                          : QStringLiteral("无数据"),
                     p.influentialCount >= 0 ? QString::number(p.influentialCount)
                                             : QStringLiteral("无数据"),
                     p.abstract.left(400));
        };
        const QString material = QStringLiteral("文献A：\n%1\n\n文献B：\n%2")
                                     .arg(describe(pair.at(0), QStringLiteral("A")),
                                          describe(pair.at(1), QStringLiteral("B")));
        LlmUtils::ChatParams params;
        params.maxNewTokens = 2048;
        params.temperature = 0.3;
        const QString prompt = QStringLiteral(
            "你是学术文献评审助手。以下是从学术数据库取到的两篇论文元数据。"
            "请只依据材料对比两篇论文哪个更精良：\n"
            "1. 先输出一张 Markdown 管道表格（列：维度/文献A/文献B；行：被引数、年份、"
            "发表venue、核心方法与贡献、适用场景）——表格各格只准用材料内数据；\n"
            "2. 表格后给一行结论（「结论：文献A/B 更精良，因为…」引用具体数字）；\n"
            "3. 除表格与结论外不要输出其它内容；材料不足的格子如实写「材料未提供」。\n\n%1")
            .arg(material);
        dump(QStringLiteral("\nLLM 对比分析中…"));
        pairOk = waitSignal(
            [&](const std::function<void()> &done) {
                LlmUtils::postChat(
                    prompt, params,
                    [&](const QString &full) {
                        compareAnswer = full;
                        done();
                    },
                    [&](const QString &err) {
                        dump(QStringLiteral("对比失败：%1").arg(err));
                        done();
                    },
                    [](const QString &) {});
            },
            120000);
    } else {
        dump(QStringLiteral("论文匹配失败：%1").arg(pairErr));
    }
    if (!pairOk || compareAnswer.isEmpty()) {
        dump(QStringLiteral("对比未完成（成稿仅含检索部分）"));
    } else {
        dump(QStringLiteral("\n—— AI 对比成稿 ——"));
        dump(compareAnswer);
    }

    // ---------- 产物：演示 Markdown（"保存于文档"的形态实证） ----------
    {
        QFile md(g_outDir + QStringLiteral("/01_文献检索演示.md"));
        if (md.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&md);
                        ts << "# 文献检索演示（AI 助手 · 真实运行）\n\n";
            ts << "> 检索主题：" << query << " ｜ 时间："
               << QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm") << "\n\n## 检索结果\n\n";
            for (int i = 0; i < papers.size(); ++i)
                ts << "- " << paperLine(papers.at(i), i + 1) << "\n";
            ts << "\n## AI 点评\n\n" << findAnswer << "\n";
        }
        if (!compareAnswer.isEmpty()) {
            QFile md2(g_outDir + QStringLiteral("/02_文献对比演示.md"));
            if (md2.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&md2);
                                ts << "# 文献对比演示（AI 助手 · 真实运行）\n\n";
                ts << "> 《" << pair.value(0).title << "》 vs 《" << pair.value(1).title
                   << "》\n\n" << compareAnswer << "\n";
            }
        }
        dump(QStringLiteral("\n演示稿已保存：\n  %1/01_文献检索演示.md\n  %1/02_文献对比演示.md")
                 .arg(g_outDir));
    }
    dump(QStringLiteral("\n== 演示完成 =="));
    return 0;
}
