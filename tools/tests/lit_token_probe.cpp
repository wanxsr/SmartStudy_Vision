// ===== P0a-2 深读预算校准探针（离屏，真实网络 + 主程序真实 Key）=====
// 考题分两组独立记录（用户纪律）：叙述组验 token 预算（答案在连续正文段落里）；
// 表格组验文本层保真度（答案在 Table 里——PDF 文本流对表格的还原先天脆弱）。
// 两个预算模式：A=9000 字符（现状口径，从头截）/ B=全篇。
// 逐请求记录：prompt 字符数、首 token 延迟(ms)、总耗时(ms)、回答字符数、回答全文。
// 另产出：含 "Table 3" 的页 page_text 原样摘录（P1 图表理解的输入样本，勿丢）。
// 用法: tools/lit_token_probe.sh
#include <QGuiApplication>
#include <QNetworkReply>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QTextStream>
#include <QTimer>
#include <QVector>

#include "llmutils.h"
#include "settingsdialog.h"

#include <QNetworkReply>

#include <cstdio>
#include <functional>

struct CalibResult
{
    QString mode;            // "A(9K)" / "B(全篇)" / "CAL"
    QString qLabel;
    int promptChars = 0;
    int completionChars = 0;
    qint64 firstMs = -1;
    qint64 totalMs = -1;
    qint64 usagePrompt = -1;     // 服务端 usage（2026-11-14 补测）
    qint64 usageCompletion = -1; // -1 = 服务端未回
    bool ok = false;
    QString answer;
};

// 同步执行一次流式问答；首 token = 首个 onDelta 的时刻
static CalibResult runOne(const QString &mode, const QString &qLabel, const QString &prompt)
{
    CalibResult r;
    r.mode = mode;
    r.qLabel = qLabel;
    r.promptChars = prompt.size();

    QElapsedTimer timer;
    timer.start();
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    bool done = false;
    LlmUtils::ChatParams params;
    params.maxNewTokens = 2048;
    params.temperature = 0.3;
    params.usagePromptTokens = &r.usagePrompt;       // usage 补测（2026-11-14）
    params.usageCompletionTokens = &r.usageCompletion;
    LlmUtils::postChat(
        prompt, params,
        [&](const QString &full) {
            r.answer = full;
            r.totalMs = timer.elapsed();
            done = true;
            loop.quit();
        },
        [&](const QString &err) {
            r.answer = QStringLiteral("失败：%1").arg(err);
            r.totalMs = timer.elapsed();
            done = true;
            loop.quit();
        },
        [&](const QString &) {
            if (r.firstMs < 0)
                r.firstMs = timer.elapsed();
        });

    guard.start(180000);
    loop.exec();
    r.completionChars = r.answer.size();
    r.ok = done && !r.answer.startsWith(QStringLiteral("失败："));
    return r;
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    // 与主程序同源配置：读真实 API Key（只读，不写）
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));

    // 产物固定落 docs/probes/（此前写 exe 旁会被探针脚本的 rm -rf 清掉——2026-11-14 修正）
    const QString outDir =
        QStringLiteral("D:/Project/qt-project/Knowledge_Mapping/docs/probes");
    const QString pdf = QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/samples/attention_1706.03762.pdf");
    if (!QFileInfo(pdf).exists()) {
        std::printf("样本缺失：%s\n", pdf.toLocal8Bit().constData());
        return 2;
    }
    if (AppSettings::llmApiKey().isEmpty()) {
        std::printf("未读到在线 API Key（ZhiYing 主程序配置）\n");
        return 2;
    }

    // ---- 全文提取（页级标记）----
    QPdfDocument doc;
    if (doc.load(pdf) != QPdfDocument::Error::None) {
        std::printf("PDF 打不开\n");
        return 2;
    }
    QString fullText;
    for (int i = 0; i < doc.pageCount(); ++i) {
        QString t = doc.getAllText(i).text();
        if (t.isNull())
            t.clear();
        if (t.trimmed().isEmpty())
            continue;
        fullText += QStringLiteral("[第%1页]\n%2\n\n").arg(i + 1).arg(t.trimmed());
    }
    const int fullChars = fullText.size();
    std::printf("全文字符数：%d（按英文粗估 token ≈ %d）\n", fullChars, fullChars / 4);

    // ---- Table 3 所在页原样摘录（文本层保真度证据；P1 图表理解的输入样本）----
    {
        QFile ex(outDir + QStringLiteral("/table3_excerpt.txt"));
        if (ex.open(QIODevice::WriteOnly | QIODevice::Text)) {
            for (int i = 0; i < doc.pageCount(); ++i) {
                QString t = doc.getAllText(i).text();
                if (t.isNull())
                    t.clear();
                if (t.contains(QStringLiteral("Table 3")))
                    ex.write(QStringLiteral("---- 第 %1 页 ----\n").arg(i + 1).toUtf8()
                             + t.toUtf8());
            }
        }
        std::printf("Table 3 摘录已存：table3_excerpt.txt\n");
    }

    // ---- 考题两组 × 预算两模式 ----
    struct Qa
    {
        const char *label;
        QString q;
    };
    const QVector<Qa> questions = {
        { "叙述1-贡献", QStringLiteral("这篇论文的主要贡献是什么？相比 RNN 和 CNN 有哪些优势？") },
        { "叙述2-局限", QStringLiteral("作者在论文中承认了哪些局限或不足？") },
        { "表格1-消融", QStringLiteral("Table 3 的消融实验中，哪个变体对 (EN-DE) BLEU 的贡献最大？给出该行数据。") },
        { "表格2-BLEU", QStringLiteral("Table 2 中 Transformer (big) 模型在 EN-DE 和 EN-FR 上的 BLEU 分别是多少？") },
    };

    QFile md(outDir + QStringLiteral("/p0a_calibration_report.md"));
    md.open(QIODevice::WriteOnly | QIODevice::Text);
    QTextStream ts(&md);
    ts << "# P0a-2 深读预算校准报告（2026-11-14 重跑补 usage token）\n\n";
    ts << "> 样本：Attention Is All You Need（15 页，全文 " << fullChars
       << " 字符）｜模型：" << LlmUtils::onlineChatModel() << "\n\n";
    ts << "## 结果矩阵\n\n| 模式 | 考题 | prompt字符 | usage_prompt | usage_completion | "
          "prompt字符/token | 首(实验)token(ms) | 总耗时(ms) | 判定 |\n|---|---|---|---|---|---|---|---|---|\n";

    for (bool full : { false, true }) {
        const QString mode = full ? QStringLiteral("B(全篇)") : QStringLiteral("A(9K)");
        const QString material = full ? fullText : fullText.left(9000);
        std::printf("\n===== 模式 %s（材料 %d 字符）=====\n",
                    mode.toLocal8Bit().constData(), material.size());
        for (const Qa &qa : questions) {
            const QString prompt = QStringLiteral(
                "你是学术文献深读助手。以下是文献《Attention Is All You Need》的全文材料（按页分段）。"
                "请只依据材料回答：每条结论句末标注 [第N页] 页码；材料里没有的如实说明；控制在 500 字内。\n\n"
                "%1\n\n用户问题：%2").arg(material, qa.q);
            CalibResult r = runOne(mode, qa.label, prompt);
            const qreal charsPerTok = r.usagePrompt > 0
                                          ? qreal(r.promptChars) / r.usagePrompt
                                          : -1;
            ts << "| " << r.mode << " | " << r.qLabel << " | " << r.promptChars << " | "
               << r.usagePrompt << " | " << r.usageCompletion << " | "
               << (charsPerTok > 0 ? QString::number(charsPerTok, 'f', 2) : QStringLiteral("—"))
               << " | " << r.firstMs << " | " << r.totalMs << " | " << (r.ok ? "✅" : "❌") << " |\n";
            ts.flush();
            std::printf("[%s] %s | usage p=%lld c=%lld | 首 %lldms | 总 %lldms | %s\n",
                        mode.toLocal8Bit().constData(), qa.label, r.usagePrompt,
                        r.usageCompletion, r.firstMs, r.totalMs,
                        r.ok ? "OK" : r.answer.left(40).toLocal8Bit().constData());
            QFile ans(outDir + QStringLiteral("/answer_%1_%2.md")
                                 .arg(mode.left(1), QString(qa.label).split(QLatin1Char('-')).first()));
            if (ans.open(QIODevice::WriteOnly | QIODevice::Text))
                ans.write(r.answer.toUtf8());
        }
    }

    // ---- 纯中文校准（无材料）：中文字符↔token 换算系数（深读中文长文路由用）----
    ts << "\n## 纯中文换算校准\n\n| 校准样本 | 字符数 | usage_prompt | usage_completion | 字符/token | 判定 |\n|---|---|---|---|---|---|\n";
    const QString zhSample = QStringLiteral(
        "知识图谱是一种用图结构表示知识的技术。节点代表实体，边代表实体之间的关系。"
        "在智能教育场景中，知识图谱可以把一门课程的章节、知识点和典型例题组织成网络，"
        "帮助学生看清概念之间的依赖关系。例如，学习二叉树的遍历之前，需要先理解栈与递归；"
        "掌握哈希表之前，应当熟悉数组与取模运算。系统可以据此推荐下一步该学什么，"
        "并在用户提问时沿着图谱找到相关的讲解片段。相比线性大纲，图谱更能暴露知识的前置链条，"
        "也更容易定位薄弱环节。本段文字用于测量中文文本与分词 token 的换算比例。");
    {
        const QString prompt = QStringLiteral(
            "请用一句话概括下面这段话的主题：\n%1").arg(zhSample);
        CalibResult r = runOne(QStringLiteral("CAL"), QStringLiteral("中文摘要"), prompt);
        const qreal charsPerTok = r.usagePrompt > 0 ? qreal(r.promptChars) / r.usagePrompt : -1;
        ts << "| 中文段落摘要 | " << r.promptChars << " | " << r.usagePrompt << " | "
           << r.usageCompletion << " | "
           << (charsPerTok > 0 ? QString::number(charsPerTok, 'f', 2) : QStringLiteral("—"))
           << " | " << (r.ok ? "✅" : "❌") << " |\n";
        std::printf("[CAL] 中文摘要 | usage p=%lld c=%lld | %s\n", r.usagePrompt,
                    r.usageCompletion, r.ok ? "OK" : r.answer.left(40).toLocal8Bit().constData());
    }
    ts << "\n## 回答全文\n\n";
    ts.flush();
    md.close();

    std::printf("\n报告与回答全文见 %s\n", outDir.toLocal8Bit().constData());
    return 0;
}
