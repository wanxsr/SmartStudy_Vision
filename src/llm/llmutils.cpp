#include "llmutils.h"

#include "settingsdialog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>

namespace LlmUtils {

namespace {
// tools/llama 的候选目录（开发：exe 在 build/deploy-release，向上两级到项目根；
// 打包：exe 旁 tools/llama）
QList<QDir> llamaDirs()
{
    QList<QDir> dirs;
    const QString app = QCoreApplication::applicationDirPath();
    auto add = [&dirs](const QString &p) {
        const QDir d(p);
        if (d.exists())
            dirs << d;
    };
    add(QDir(app).absoluteFilePath(QStringLiteral("../../tools/llama")));
    add(QDir(app).absoluteFilePath(QStringLiteral("../tools/llama")));
    add(QDir(app).absoluteFilePath(QStringLiteral("tools/llama")));
    add(QStringLiteral("tools/llama")); // 从项目根启动（开发脚本等）
    return dirs;
}
} // namespace

QString locateLlamaCli()
{
    const QString override = AppSettings::llamaCliPath();
    if (!override.isEmpty() && QFileInfo::exists(override))
        return override;
    if (!override.isEmpty())
        return override; // 显式配置但不存在：仍返回该值，由调用方按"未就绪"处理
    for (const QDir &d : llamaDirs()) {
        const QString cand = d.absoluteFilePath(QStringLiteral("llama-cli.exe"));
        if (QFileInfo::exists(cand))
            return cand;
    }
    return QString();
}

QString locateGguf(const QString &overridePath, const QStringList &priorityKeywords,
                   const QStringList &discardKeywords)
{
    const QString override = overridePath.trimmed();
    if (!override.isEmpty() && QFileInfo::exists(override))
        return override;

    QStringList files; // 绝对路径
    for (const QDir &d : llamaDirs())
        for (const QString &name : d.entryList(QStringList{QStringLiteral("*.gguf")}, QDir::Files))
            files << d.absoluteFilePath(name);
    if (files.isEmpty())
        return QString();

    auto discard = [&discardKeywords](const QString &abs) {
        const QString n = QFileInfo(abs).fileName().toLower();
        for (const QString &k : discardKeywords)
            if (n.contains(k.toLower()))
                return true;
        return false;
    };
    // 优先关键词（有序）；都无则第一个未剔除的 gguf
    QString fallback;
    QStringList remaining;
    for (const QString &abs : files) {
        if (discard(abs))
            continue;
        remaining << abs;
        if (fallback.isEmpty())
            fallback = abs;
    }
    for (const QString &kw : priorityKeywords) {
        const QString k = kw.toLower();
        for (const QString &abs : remaining)
            if (QFileInfo(abs).fileName().toLower().contains(k))
                return abs;
    }
    return fallback;
}

QString stripAnsi(const QString &s)
{
    static const QRegularExpression ansiRe(QStringLiteral("\\x1b\\[[0-9;]*m"));
    QString t = s;
    t.remove(ansiRe);
    return t;
}

QHash<int, QString> parseNumberedLineMap(const QString &out)
{
    static const QRegularExpression re(QStringLiteral("^\\s*(\\d+)\\s*[.、:：)）]\\s*(.+)$"));
    QHash<int, QString> map;
    const QStringList lines = out.split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = stripAnsi(raw);
        const QRegularExpressionMatch m = re.match(line.trimmed());
        if (!m.hasMatch())
            continue;
        bool ok = false;
        const int idx = m.captured(1).toInt(&ok);
        if (ok && idx >= 1)
            map[idx] = m.captured(2).trimmed();
    }
    return map;
}

QVector<QString> parseNumberedLines(const QString &out, int expected)
{
    const QHash<int, QString> byIndex = parseNumberedLineMap(out);
    QVector<QString> result(expected);
    for (int i = 0; i < expected; ++i) {
        const QHash<int, QString>::const_iterator it = byIndex.constFind(i + 1);
        if (it == byIndex.cend())
            return {}; // 有缺行 → 整批不可信
        result[i] = it.value();
    }
    return result;
}

} // namespace LlmUtils