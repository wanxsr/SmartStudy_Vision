// ===== 深读引擎核心（纯函数层，2026-11-14 P0a 第 2 块）=====
//        双路径路由的三个纯函数 + 门控常量：mainwindow（落库消费）与
//        tools/tests/deepread_selftest.cpp（自测抽真实实现编译）共享同一实现，
//        不存在两份漂移（同 pagelinegroup.h 模式）。
#ifndef DEEPREADCORE_H
#define DEEPREADCORE_H

#include <QHash>
#include <QPair>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>
#include <algorithm>

namespace DeepRead {

// 路由门控（用户定案 2026-11-13）：字符 ≤100K 且估 token ≤ 60% 窗口 → 全上下文；
// 否则分段检索。窗口按 glm-4-flash 128K 计；换收费长窗模型只调 kWindowTokens。
constexpr int kFullContextChars = 100000;
constexpr qint64 kWindowTokens = 131072;
constexpr double kWindowTokenRatio = 0.6;

// 字符 → token 粗估。系数取 lit_token_probe 实测（docs/probes/p0a_calibration_report.md
// usage 列持续校准）：英文 ≈4 字符/token，中文 ≈1.5 字符/token（即 0.67 tok/char）。
// 深读路由用粗估即可——误差由 60% 窗口余量吸收；App 内每次请求的 usage 记日志持续校准。
inline qint64 estimateTokens(const QString &s)
{
    qint64 cjk = 0, other = 0;
    for (const QChar ch : s) {
        const ushort u = ch.unicode();
        if ((u >= 0x2E80 && u <= 0x9FFF) || (u >= 0x3000 && u <= 0x303F)
            || (u >= 0xFF00 && u <= 0xFFEF))
            ++cjk;
        else if (!ch.isSpace())
            ++other;
    }
    return cjk * 2 / 3 + other / 4;
}

inline bool routeFullContext(qint64 totalChars, qint64 estimatedTokens)
{
    return totalChars <= kFullContextChars
           && estimatedTokens <= qint64(kWindowTokens * kWindowTokenRatio);
}

// 深读问题 → 检索词（>100K 长文分段的页打分用；标点/空白切分 + 中文单字虚词二次切分，
// ≥2 字内容词。中文无空格：首版只按标点切会产出「的消融实验中」这类整段 term——页文本
// 不可能 contains 它，打分全 miss（自测抓到，2026-11-14）。单字虚词作分隔符宁过切勿欠切：
// 误切「中文」→「文」丢一词无伤大局，欠切则整段 term 全部 miss 使分段检索失效）
inline QStringList questionTerms(const QString &question)
{
    static const QRegularExpression sep(QStringLiteral(
        "[\\s，。！？；：、（）()\\[\\]{}\"'“”·.…?!:;,"
        "的了是在和与及对于把被将使从到向让给或及而则所以因由至之其该各每就最更很"
        "个些么何样何如那这吧吗呢啊中里内上下前后时间当时"
        "]+"));
    static const QStringList kStop = {
        QStringLiteral("论文"), QStringLiteral("文献"), QStringLiteral("给出"),
        QStringLiteral("请问"), QStringLiteral("告诉"), QStringLiteral("说明"),
        QStringLiteral("the"),  QStringLiteral("and"),  QStringLiteral("for"),
        QStringLiteral("what"), QStringLiteral("which"), QStringLiteral("how"),
        QStringLiteral("are"),  QStringLiteral("was")};
    QStringList terms;
    for (const QString &t : question.split(sep, Qt::SkipEmptyParts)) {
        const QString w = t.trimmed();
        if (w.size() < 2 || kStop.contains(w.toLower()))
            continue;
        terms << w;
    }
    return terms;
}

// 证据卡逐条核验（2026-11-14，抗幻觉纪律）：引用片段去掉全部空白后必须是指定页
// 文本的子串——模型逐字引用时略有空白差异不致死，编造的片段必被剔除。
// 返回 (页号, 引文) 通过表；droppedOut 可空，回传剔除条数。
inline QVector<QPair<int, QString>> verifyEvidenceLines(
    const QString &evidenceSection, const QHash<int, QString> &pageTextByNo, int *droppedOut = nullptr)
{
    static const QRegularExpression lineRe(QStringLiteral("^[•\\-*·]\\s*(.+)$"));
    static const QRegularExpression pageRe(QStringLiteral("\\[第\\s*(\\d{1,4})\\s*页\\]"));
    static const QRegularExpression quoteRe(QStringLiteral("[\"“]([^\"”]{4,120})[\"”]"));
    QVector<QPair<int, QString>> out;
    if (droppedOut)
        *droppedOut = 0;
    const QStringList lines = evidenceSection.split(QLatin1Char('\n'));
    for (QString line : lines) {
        line = line.trimmed();
        const QRegularExpressionMatch lm = lineRe.match(line);
        if (!lm.hasMatch())
            continue;
        const QString body = lm.captured(1);
        const QRegularExpressionMatch pm = pageRe.match(body);
        if (!pm.hasMatch())
            continue;
        const int page = pm.captured(1).toInt();
        QString quote = quoteRe.match(body).captured(1);
        if (quote.isEmpty()) {
            // 未加引号：去掉页锚与首尾标点后整段当引用尝试（宁严勿松，验证不过即剔除）
            quote = body;
            quote.remove(pageRe);
            quote.remove(QRegularExpression(QStringLiteral("^[\\s:：]+|[\\s。；;]+$")));
        }
        if (page <= 0 || quote.size() < 4)
            continue;
        const QString pageText = pageTextByNo.value(page);
        if (pageText.isEmpty())
            continue;
        static const QRegularExpression wsRe(QStringLiteral("\\s+"));
        QString nq = quote;
        nq.remove(wsRe);
        QString np = pageText;
        np.remove(wsRe);
        if (np.contains(nq, Qt::CaseInsensitive))
            out.append({ page, quote.trimmed() });
        else if (droppedOut)
            ++*droppedOut;
    }
    return out;
}

} // namespace DeepRead

#endif // DEEPREADCORE_H
