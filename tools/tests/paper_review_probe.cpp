// ===== 多篇综述真链路测验（三篇试验论文组合，真实网络）=====
// 复用 dispatchPaperReview 同款提示词口径（对比矩阵+综述+分篇要点，[论文N] 编号），
// 材料=三篇首 6000 字。产物 docs/probes/paper_review_sample.md（知识库同款结构）。
#include <QGuiApplication>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QTimer>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QVector>

#include "llmutils.h"
#include "settingsdialog.h"

#include <cstdio>

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYing"));
    QCoreApplication::setApplicationName(QStringLiteral("ZhiYing"));
    if (AppSettings::llmApiKey().isEmpty()) {
        std::printf("未读到在线 API Key\n");
        return 2;
    }
    const QString dir = QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/samples/templates");
    const QStringList files = {
        QStringLiteral("Attention Is All You Need (1706.03762).pdf"),
        QStringLiteral("BERT Pre-training (1810.04805).pdf"),
        QStringLiteral("Generative Adversarial Networks (1406.2661).pdf"),
    };
    QString material;
    for (int i = 0; i < files.size(); ++i) {
        QPdfDocument doc;
        if (doc.load(QDir(dir).filePath(files.at(i))) != QPdfDocument::Error::None) {
            std::printf("打不开：%s\n", files.at(i).toLocal8Bit().constData());
            return 1;
        }
        QString text;
        for (int p = 0; p < doc.pageCount() && text.size() < 6000; ++p) {
            QString t = doc.getAllText(p).text();
            if (t.isNull())
                t.clear();
            text += t.trimmed() + QStringLiteral("\n");
        }
        material += QStringLiteral("【论文%1】%2\n%3\n\n")
                        .arg(i + 1)
                        .arg(QFileInfo(files.at(i)).completeBaseName(), text.left(6000));
    }
    const QString prompt = QStringLiteral(
        "你是学术综述助手。以下是 %1 篇文献的材料（每篇带【论文N】编号，含标题页/摘要/引言）。"
        "请输出一篇跨篇综述，Markdown 结构固定：\n\n"
        "## 对比矩阵\n| # | 论文 | 方法/主题 | 核心贡献 | 适用场景 |\n|---|---|---|---|---|\n"
        "（每篇一行，材料未提供的小格写「材料未提供」）\n\n"
        "## 综述\n（400~700 字：共同主题、各篇差异与联系、整体趋势；每条关键论断句末标注 [论文N] 编号）\n\n"
        "## 分篇要点\n（每篇 2~3 条要点，[论文N] 开头）\n\n"
        "规则：只准使用材料内信息，禁止编造。\n\n%2").arg(files.size()).arg(material);

    QElapsedTimer tm;
    tm.start();
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    QString out, errOut;
    bool ok = false;
    LlmUtils::postChat(
        prompt, LlmUtils::ChatParams(),
        [&](const QString &full) { out = full; ok = true; loop.quit(); },
        [&](const QString &e) { errOut = e; loop.quit(); });
    guard.start(180000);
    loop.exec();
    const qint64 ms = tm.elapsed();
    const bool hasMatrix = out.contains(QStringLiteral("对比矩阵"));
    const bool hasRefs = out.contains(QStringLiteral("[论文1]")) && out.contains(QStringLiteral("[论文3]"));
    QString report;
    report += QStringLiteral("# 多篇综述真链路测验（三篇试验论文，2026-11-15）\n\n");
    report += QStringLiteral("| 环节 | 结果 |\n|---|---|\n"
                             "| 请求完成 | %1（%2ms） |\n"
                             "| 产物含对比矩阵 | %3 |\n"
                             "| 产物含 [论文N] 编号引用 | %4 |\n\n")
                  .arg(ok ? QStringLiteral("✅") : QStringLiteral("❌ ") + errOut.left(80))
                  .arg(ms)
                  .arg(hasMatrix ? QStringLiteral("✅") : QStringLiteral("❌"))
                  .arg(hasRefs ? QStringLiteral("✅") : QStringLiteral("❌"));
    report += QStringLiteral("\n--- 综述全文（知识库 paper_review 文档同款结构）---\n\n%1\n").arg(out);
    QFile rf(QStringLiteral(
        "D:/Project/qt-project/Knowledge_Mapping/docs/probes/paper_review_sample.md"));
    if (rf.open(QIODevice::WriteOnly | QIODevice::Text))
        rf.write(report.toUtf8());
    std::printf("ok=%d matrix=%d refs=%d %lldms\n产物流:", ok, hasMatrix, hasRefs, ms);
    return (ok && hasMatrix && hasRefs) ? 0 : 1;
}
