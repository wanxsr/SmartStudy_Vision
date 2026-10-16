// 本地解析校验工具（LLM 自测用，非产品代码）：
//   直接从 src 提取的解析函数（stripAnsi / parseNumberedLineMap /
//   parseNumberedLines / editDistance 护栏）跑真实 llama-cli 输出，
//   验证“模型输出 → 应用解析逻辑”这条链是否成立。
// 用法：
//   llm_parsecheck.exe map      <outfile>                  # 打印 map 解析结果（断点识别用，允许缺行）
//   llm_parsecheck.exe full     <outfile> <expected>       # 全量对齐（打关键词用，缺行即整批失败）
//   llm_parsecheck.exe merge    <expected> <outfile>       # 合并行恢复（缺行时按行号标记切分修复）
//   llm_parsecheck.exe guard    <orig>  <corr>             # 单条编辑距离护栏判定，打印 ACCEPT/REJECT
//   llm_parsecheck.exe polish   <outfile> <expected> <origfile>  # 校对链：全量对齐 + 逐行护栏
#include "parsers_inline.h"

#include <QCoreApplication>
#include <QFile>
#include <QTextStream>

#include <cstdio>

using namespace LlmUtilsGen;
using namespace EditGuard;

int fail(const char *msg)
{
    std::printf("PARSE_FAIL: %s\n", msg);
    fflush(stdout);
    return 1;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    if (argc < 3) {
        std::printf("usage: llm_parsecheck <map|guard|polish> ...\n");
        return 2;
    }
    const QString mode = QString::fromLocal8Bit(argv[1]);

    if (mode == QLatin1String("map")) {
        QFile f(QString::fromLocal8Bit(argv[2]));
        if (!f.open(QFile::ReadOnly))
            return fail("cannot open outfile");
        const QString out = QString::fromUtf8(f.readAll());
        const QHash<int, QString> m = parseNumberedLineMap(out);
        if (m.isEmpty())
            return fail("map empty (no 'N. text' lines found)");
        for (auto it = m.cbegin(); it != m.cend(); ++it)
            std::printf("%d\t%s\n", it.key(), it.value().toUtf8().constData());
        fflush(stdout);
        return 0;
    }

    if (mode == QLatin1String("full")) {
        QFile f(QString::fromLocal8Bit(argv[2]));
        if (!f.open(QFile::ReadOnly))
            return fail("cannot open outfile");
        const int expected = QString::fromLocal8Bit(argv[3]).toInt();
        const QString out = QString::fromUtf8(f.readAll());
        const QVector<QString> lines = parseNumberedLines(out, expected);
        if (lines.isEmpty())
            return fail("line alignment failed (batch rejected)");
        for (int i = 0; i < lines.size(); ++i)
            std::printf("%d\t%s\n", i + 1, lines.at(i).toUtf8().constData());
        fflush(stdout);
        return 0;
    }

    if (mode == QLatin1String("guard")) {
        const QString orig = QString::fromLocal8Bit(argv[2]);
        const QString corr = QString::fromLocal8Bit(argv[3]);
        const int d = editDistance(orig, corr);
        const bool ok = editDistanceWithinLimit(orig, corr);
        std::printf("dist=%d limit=%d %s  %s\n", d, qMax(2, orig.size() / 3),
                    ok ? "ACCEPT" : "REJECT", corr.toUtf8().constData());
        fflush(stdout);
        return 0;
    }

    if (mode == QLatin1String("polish")) {
        QFile f(QString::fromLocal8Bit(argv[2]));
        if (!f.open(QFile::ReadOnly))
            return fail("cannot open outfile");
        const int expected = QString::fromLocal8Bit(argv[3]).toInt();
        QFile of(QString::fromLocal8Bit(argv[4]));
        if (!of.open(QFile::ReadOnly))
            return fail("cannot open origfile");
        const QString out = QString::fromUtf8(f.readAll());
        QStringList origs = QString::fromUtf8(of.readAll()).split(QLatin1Char('\n'));
        while (!origs.isEmpty() && origs.last().trimmed().isEmpty())
            origs.removeLast();

        const QVector<QString> lines = parseNumberedLines(out, expected);
        if (lines.isEmpty())
            return fail("line alignment failed (batch rejected)");
        if (lines.size() != expected)
            return fail("line count mismatch");
        int changed = 0, rejected = 0;
        for (int i = 0; i < expected; ++i) {
            const QString &corr = lines.at(i);
            const QString &o = i < origs.size() ? origs.at(i) : QString();
            const bool keep = corr.isEmpty() || corr == o
                              || !editDistanceWithinLimit(o, corr);
            if (keep && corr != o)
                ++rejected;
            if (!keep)
                ++changed;
            std::printf("%d\t%s\t%s\t%s\n", i + 1, o.toUtf8().constData(),
                        keep ? "[KEEP]" : "[APPLY]", corr.toUtf8().constData());
        }
        std::printf("SUMMARY changed=%d rejected=%d total=%d\n", changed, rejected, expected);
        fflush(stdout);
        return 0;
    }

    if (mode == QLatin1String("merge")) {
        // 合并行恢复单测：argv[2]=expected，argv[3]=模型原始输出（含被合并的短行）
        // 用例正文来自 2026-10-16 真实失败样本：1.5B 把短行"质心"并进了上一条物理行，
        // 行首锚定解析 30 行 -> 0，整批校对失效（修复前）。
        const int expected = QString::fromLocal8Bit(argv[2]).toInt();
        QFile f(QString::fromLocal8Bit(argv[3]));
        if (!f.open(QFile::ReadOnly))
            return fail("cannot open outfile");
        const QString out = QString::fromUtf8(f.readAll());
        const QVector<QString> lines = parseNumberedLines(out, expected);
        if (lines.isEmpty())
            return fail("merge recovery failed (batch rejected)");
        for (int i = 0; i < lines.size(); ++i)
            std::printf("%d\t%s\n", i + 1, lines.at(i).toUtf8().constData());
        fflush(stdout);
        return 0;
    }

    return fail("unknown mode");
}