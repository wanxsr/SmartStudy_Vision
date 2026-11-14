// ===== 深读引擎核心自测（非产品代码）=====
// 直接编译 src/agent/deepreadcore.h（与主程序共享的真实实现，无副本）：
// 路由门控、中英文字符→token 估、问题切词、证据卡逐条核验（抗幻觉）。
// 编译：g++ -I src/agent … deepread_selftest.cpp -lQt6Core（见 tools/deepread_selftest.sh）
#include "deepreadcore.h"

#include <QCoreApplication>
#include <QString>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool cond, const QByteArray &detail = {})
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                detail.isEmpty() ? "" : "  ", detail.constData());
    if (!cond)
        ++g_fail;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);

    // ---- 1) estimateTokens：英文 ≈4 字符/tok、中文 ≈1.5 字符/tok（探针实测 3.92/1.68）----
    QString en(400, QLatin1Char('a'));
    QString zh;
    for (int i = 0; i < 150; ++i)
        zh += QStringLiteral("知");
    const qint64 enTok = DeepRead::estimateTokens(en);
    const qint64 zhTok = DeepRead::estimateTokens(zh);
    check("英文 400 字符 ≈100 tok（/4）", qAbs(enTok - 100) <= 10,
          QStringLiteral("est=%1").arg(enTok).toUtf8());
    check("中文 150 字 ≈100 tok（×2/3）", qAbs(zhTok - 100) <= 10,
          QStringLiteral("est=%1").arg(zhTok).toUtf8());

    // ---- 2) 路由门控：中英文长文验算（用户定案：字符≤100K 且 est≤60%×128K）----
    check("40K 英文字符 → 全上下文",
          DeepRead::routeFullContext(40000, DeepRead::estimateTokens(QString(40000, QLatin1Char('x')))));
    QString zh100k;
    for (int i = 0; i < 100000; ++i)
        zh100k += QStringLiteral("知");
    // 100K 中文字符 ≈ 66.7K est tok ≤ 78.6K → 放行（128K 窗口 60% 余量设计意图）
    check("100K 中文字符 → 全上下文（est 66.7K ≤ 78.6K）",
          DeepRead::routeFullContext(100000, DeepRead::estimateTokens(zh100k)));
    QString zh200k = zh100k + zh100k;
    // 200K 中文字符 ≈ 133K est tok > 78.6K → 分段
    check("200K 中文字符 → 分段（est 133K > 78.6K）",
          !DeepRead::routeFullContext(200000, DeepRead::estimateTokens(zh200k)));
    check("字符超 100K 即分段（短中文）",
          !DeepRead::routeFullContext(100001, 1000));

    // ---- 3) 问题切词：内容词保留、虚词剔除、中文二次切分防整段 term ----
    const QStringList terms = DeepRead::questionTerms(
        QStringLiteral("Table 3 的消融实验中，哪个变体对 (EN-DE) BLEU 的贡献最大？"));
    check("切词保留内容词（中文二次切分）",
          terms.contains(QStringLiteral("消融实验")) && terms.contains(QStringLiteral("变体"))
              && terms.contains(QStringLiteral("贡献")),
          QString(terms.join(QLatin1Char(','))).toUtf8());
    check("切词无整段 term（防打分全 miss）",
          std::none_of(terms.cbegin(), terms.cend(),
                       [](const QString &t) { return t.size() > 6; })
              && !terms.join(QString()).contains(QStringLiteral("的")),
          QString(terms.join(QLatin1Char(','))).toUtf8());
    check("切词含英文词", terms.contains(QStringLiteral("BLEU")),
          QString(terms.join(QLatin1Char(','))).toUtf8());

    // ---- 4) 证据卡核验：通过 / 空白差异 / 编造剔除 / 页缺失 / 无引号回退 / 材料未提供 ----
    QHash<int, QString> pages;
    pages.insert(7, QStringLiteral("The Transformer (big) model trained for English-to-German\n"
                                   "used 28.4 BLEU on the test set."));
    pages.insert(8, QStringLiteral("Training took 3.5 days on 8 P100 GPUs."));
    const QString sec = QStringLiteral(
        "依据片段：\n"
        "• [第7页] \"28.4 BLEU on the test set\"\n"
        "• [第8页] \"Training took 3.5 days on   8 P100 GPUs\"\n"   // 空白差异 → 应通过
        "• [第9页] \"this page does not exist\"\n"                  // 页缺失 → 跳过不计剔除
        "• [第7页] \"模型自己编造的片段\"\n"                          // 编造 → dropped
        "• [第7页] used 28.4 BLEU on the test set");                // 无引号纯原文 → 回退应通过
    int dropped = -1;
    const QVector<QPair<int, QString>> ok = DeepRead::verifyEvidenceLines(sec, pages, &dropped);
    check("证据核验通过 3 条", ok.size() == 3,
          QStringLiteral("ok=%1 dropped=%2").arg(ok.size()).arg(dropped).toUtf8());
    check("编造片段剔除 1 条", dropped == 1);
    check("通过条目含引文与页号",
          ok.size() == 3 && ok.at(0).first == 7 && ok.at(0).second.contains(QStringLiteral("28.4")));

    const QString none = QStringLiteral("依据片段：（材料未提供）");
    int dropped2 = -1;
    check("材料未提供节 → 0 条 0 剔除",
          DeepRead::verifyEvidenceLines(none, pages, &dropped2).isEmpty() && dropped2 == 0);

    // ---- 5) 对抗输入（五轮检测 R2）：HTML 特殊字符/无页号 bullet/页号 0/裸引号串 ----
    const QString adversarial = QStringLiteral(
        "依据片段：\n"
        "• [第7页] \"28.4 BLEU on the <b>test</b> set\"\n"   // HTML 标签注入 → 原文无此形态应剔除
        "• 引号丢失且无页号的伪造行\n"                        // 无页号 → 跳过不计剔除
        "• [第0页] \"编造页号零\"\n"                          // 页号 0 → 跳过
        "• [第7页] \"\"); drop table; --\"\n"                // SQL 注入形态 → 原文无 → 剔除
        "- [第8页] \"Training took 3.5 days on 8 P100 GPUs\""); // - 号 bullet 也接受 → 通过
    int droppedAdv = -1;
    const QVector<QPair<int, QString>> okAdv =
        DeepRead::verifyEvidenceLines(adversarial, pages, &droppedAdv);
    check("对抗输入：仅真实行通过（-号 bullet 支持）",
          okAdv.size() == 1 && okAdv.at(0).first == 8,
          QStringLiteral("ok=%1 dropped=%2").arg(okAdv.size()).arg(droppedAdv).toUtf8());
    check("对抗输入：注入形态全部剔除", droppedAdv == 2);

    std::printf("\n%s（失败 %d 项）\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
