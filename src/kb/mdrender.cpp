#include "mdrender.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

namespace MdRender {

namespace {

// [MM:SS] / [H:MM:SS]（小时位不补零，与组稿口径一致）
const QRegularExpression kTimestampRegex(
    QStringLiteral("\\[(\\d{1,2}:\\d{2}(?::\\d{2})?)\\]"));
// [文本](链接) —— 链接以 zhiying:// 开头时为跨协议跳转锚点；其余（http 等）也按锚点透出
const QRegularExpression kLinkRegex(
    QStringLiteral("\\[([^\\]\\n]+)\\]\\(([^)\\s]+)\\)"));
// ![alt](路径) 整行图片
const QRegularExpression kImageLineRegex(
    QStringLiteral("^\\s*!\\[([^\\]]*)\\]\\(([^)\\s]+)\\)\\s*$"));
// 加粗
const QRegularExpression kBoldRegex(QStringLiteral("\\*\\*([^*]+)\\*\\*"));
// ATX 标题行：1~6 个 # + 空格 + 内容（组稿方言的 #### 小节此前漏渲染成正文段落）
const QRegularExpression kHeadingRegex(QStringLiteral("^(#{1,6})\\s+(.+)$"));

// 时间戳 → 秒（锚点 #t=秒；消费端 ×1000 得毫秒）
qint64 tsToSec(const QString &ts)
{
    qint64 sec = 0;
    const QStringList parts = ts.split(QLatin1Char(':'));
    for (const QString &p : parts)
        sec = sec * 60 + p.toLongLong();
    return sec;
}

QString styleBlock()
{
    return QStringLiteral(
        "<style>"
        "h3 { font-size:15px; margin:10px 0 4px 0; color:#E6E6E6; }"
        "h4 { font-size:14px; margin:8px 0 4px 0; color:#E6E6E6; }"
        "h5 { font-size:13px; margin:6px 0 3px 0; color:#4A90D9; }"
        "h6 { font-size:12px; margin:5px 0 2px 0; color:#4A90D9; }"
        "p { margin:3px 0; line-height:1.5; }"
        "a { color:#4A90D9; }"
        "table { border-collapse:collapse; margin:4px 0; }"
        "th { border:1px solid #555555; padding:3px 10px; background:#333333; }"
        "td { border:1px solid #555555; padding:3px 10px; }"
        "</style>");
}

// 行内格式：转义 → 加粗 → md 链接 → 裸时间戳。顺序固定：先转义后格式化，
// HTML 特殊字符不会错位偏移出锚点区间。
// md 链接文本里可能含 [MM:SS]（如导出时间戳链接）——先换成占位符再跑裸时间戳
// 一遍，防止锚点文本被二次包裹成嵌套 <a>。
QString inlineMd(const QString &text)
{
    QString out = text.toHtmlEscaped();
    out.replace(kBoldRegex, QStringLiteral("<b>\\1</b>"));

    // md 链接 → 占位符（\x01N\x02），稍后还原
    QStringList anchors;
    QString staged;
    int last = 0;
    QRegularExpressionMatchIterator it = kLinkRegex.globalMatch(out);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        staged += out.mid(last, m.capturedStart() - last);
        staged += QChar(0x01) + QString::number(anchors.size()) + QChar(0x02);
        anchors << QStringLiteral("<a href=\"%1\">%2</a>")
                       .arg(QString(m.captured(2))
                                .replace(QLatin1Char('"'), QStringLiteral("%22")),
                            m.captured(1));
        last = m.capturedEnd();
    }
    staged += out.mid(last);

    // 裸时间戳 → #t=秒 锚点（旧稿/正文时间引用；占位符不含 [] 不会被误匹配）
    QString ts;
    last = 0;
    QRegularExpressionMatchIterator tIt = kTimestampRegex.globalMatch(staged);
    while (tIt.hasNext()) {
        const QRegularExpressionMatch m = tIt.next();
        ts += staged.mid(last, m.capturedStart() - last);
        ts += QStringLiteral("<a href=\"#t=%1\">%2</a>")
                  .arg(QString::number(tsToSec(m.captured(1))), m.captured(0));
        last = m.capturedEnd();
    }
    ts += staged.mid(last);

    // 还原 md 链接锚点
    for (int i = anchors.size() - 1; i >= 0; --i)
        ts.replace(QChar(0x01) + QString::number(i) + QChar(0x02), anchors.at(i));
    return ts;
}

// 表格分隔行：| --- | :---: | 形态（每格只允许 : 与 -）
bool isTableSeparator(const QString &line)
{
    const QString body = line.trimmed();
    if (!body.startsWith(QLatin1Char('|')))
        return false;
    QString inner = body.mid(1);
    if (inner.endsWith(QLatin1Char('|')))
        inner.chop(1);
    if (inner.trimmed().isEmpty())
        return false;
    const QStringList cells = inner.split(QLatin1Char('|'));
    for (const QString &c : cells) {
        const QString t = c.trimmed();
        bool ok = !t.isEmpty();
        for (const QChar ch : t)
            if (ch != QLatin1Char('-') && ch != QLatin1Char(':'))
                ok = false;
        if (!ok)
            return false;
    }
    return true;
}

// | a | b | → ["a","b"]（去首尾空段）
QStringList tableCells(const QString &line)
{
    QString body = line.trimmed();
    if (body.startsWith(QLatin1Char('|')))
        body = body.mid(1);
    if (body.endsWith(QLatin1Char('|')))
        body.chop(1);
    QStringList cells;
    for (const QString &c : body.split(QLatin1Char('|')))
        cells << c.trimmed();
    return cells;
}

// 表格块 → <table>；首行为表头（紧跟分隔行），其余为数据行
QString tableToHtml(const QStringList &rows)
{
    QString html = QStringLiteral("<table>");
    bool header = true;
    for (const QString &row : rows) {
        if (isTableSeparator(row))
            continue;
        html += QStringLiteral("<tr>");
        for (const QString &cell : tableCells(row)) {
            if (header)
                html += QStringLiteral("<th>%1</th>").arg(inlineMd(cell));
            else
                html += QStringLiteral("<td>%1</td>").arg(inlineMd(cell));
        }
        html += QStringLiteral("</tr>");
        header = false;
    }
    html += QStringLiteral("</table>");
    return html;
}

// 图片行 → <img>（baseDir 解析相对路径）；无 baseDir 显示占位
QString imageToHtml(const QString &alt, const QString &rel, const QString &baseDir)
{
    if (baseDir.isEmpty()) {
        return QStringLiteral("<p style=\"color:#9E9E9E;\">[图]%1</p>")
            .arg(alt.toHtmlEscaped());
    }
    QString abs = rel;
    if (!QFileInfo(rel).isAbsolute())
        abs = QDir(baseDir).filePath(rel);
    abs = QDir::fromNativeSeparators(abs);
    if (!QFileInfo::exists(abs))
        return QStringLiteral("<p style=\"color:#9E9E9E;\">[图缺失] %1</p>")
            .arg(alt.toHtmlEscaped());
    return QStringLiteral("<p style=\"margin:4px 0;\"><img src=\"file:///%1\" "
                          "style=\"max-width:100%;border:1px solid #444444;border-radius:4px;\"></p>")
        .arg(abs.toHtmlEscaped());
}

} // namespace

QString toHtml(const QString &md, const QString &baseDir)
{
    const QStringList lines = md.split(QLatin1Char('\n'));
    QString html = styleBlock();

    int i = 0;
    while (i < lines.size()) {
        const QString line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            ++i;
            continue;
        }

        // ---- 代码围栏（公式载体）----
        if (trimmed.startsWith(QStringLiteral("```"))) {
            ++i;
            QStringList code;
            while (i < lines.size() && !lines.at(i).trimmed().startsWith(QStringLiteral("```"))) {
                code << lines.at(i).toHtmlEscaped();
                ++i;
            }
            ++i; // 收尾围栏（文件末尾缺失时防御）
            html += QStringLiteral(
                        "<div style=\"font-family:Consolas,monospace;background:#1E1E1E;"
                        "color:#D4D4D4;border-radius:4px;padding:6px 10px;margin:4px 0;"
                        "white-space:pre-wrap;\">%1</div>")
                        .arg(code.join(QStringLiteral("<br>")));
            continue;
        }

        // ---- 表格块：连续 | 行且第二行是分隔行 ----
        if (trimmed.startsWith(QLatin1Char('|'))) {
            QStringList block;
            int j = i;
            while (j < lines.size() && lines.at(j).trimmed().startsWith(QLatin1Char('|'))) {
                block << lines.at(j);
                ++j;
            }
            if (block.size() >= 2 && isTableSeparator(block.value(1))) {
                html += tableToHtml(block);
                i = j;
                continue;
            }
            // 不是合法表格：退回逐行正文处理（走下方段落逻辑，本行先落地）
        }

        // ---- 整行图片 ----
        const QRegularExpressionMatch img = kImageLineRegex.match(line);
        if (img.hasMatch()) {
            html += imageToHtml(img.captured(1), img.captured(2), baseDir);
            ++i;
            continue;
        }

        // ---- callout（自测题）：> [!question] 题干 / > [!success]- 答案 ----
        if (trimmed.startsWith(QStringLiteral("> [!"))) {
            const int typeEnd = trimmed.indexOf(QLatin1Char(']'), 5);
            const QString type = trimmed.mid(4, typeEnd - 4).toLower(); // question/success/...
            const QString headRest = trimmed.mid(typeEnd + 1).trimmed(); // 标题行剩余（可当首行正文）
            ++i;
            QStringList body;
            if (!headRest.isEmpty())
                body << headRest;
            while (i < lines.size() && lines.at(i).trimmed().startsWith(QLatin1Char('>'))
                   && !lines.at(i).trimmed().startsWith(QStringLiteral("> [!"))) {
                body << lines.at(i).trimmed().mid(1).trimmed();
                ++i;
            }
            const QString bodyHtml = inlineMd(body.join(QLatin1Char('\n')))
                                         .replace(QLatin1Char('\n'), QStringLiteral("<br>"));
            if (type == QLatin1String("question")) {
                html += QStringLiteral("<p><b>Q：</b>%1</p>").arg(bodyHtml);
            } else if (type == QLatin1String("success")
                       || type == QLatin1String("answer")) {
                html += QStringLiteral(
                            "<p style=\"color:#9E9E9E;\"><i>答案：%1</i></p>")
                            .arg(bodyHtml);
            } else {
                // 未知 callout：按普通引用渲染
                html += QStringLiteral("<p style=\"color:#9E9E9E;\"><i>%1</i></p>").arg(bodyHtml);
            }
            continue;
        }

        // ---- 标题（#~###### 通吃；1~4 级映射 h3~h6，更深的罕见层级按 h6 兜底）----
        {
            const QRegularExpressionMatch hm = kHeadingRegex.match(trimmed);
            if (hm.hasMatch()) {
                static const char *kHeadingTags[4] = {"h3", "h4", "h5", "h6"};
                const int level = qMin(hm.captured(1).size(), 4);
                html += QStringLiteral("<%1>%2</%1>")
                            .arg(QLatin1String(kHeadingTags[level - 1]),
                                 inlineMd(hm.captured(2)));
                ++i;
                continue;
            }
        }
        if (trimmed.startsWith(QStringLiteral("> ")))
            html += QStringLiteral("<p style=\"color:#9E9E9E;\"><i>%1</i></p>")
                        .arg(inlineMd(trimmed.mid(2)));
        else {
            // 列表项（含导图缩进大纲）：前导空格层级 → 左缩进
            const int indent = line.size() - trimmed.size();
            const bool isItem = trimmed.startsWith(QStringLiteral("- "));
            const int margin = 2 + (indent / 2) * 16;
            QString body = isItem ? trimmed.mid(2) : line;
            const QString bullet = isItem ? QStringLiteral("• ") : QString();
            html += QStringLiteral("<p style=\"margin:3px 0 3px %1px;\">%2%3</p>")
                        .arg(QString::number(margin), bullet, inlineMd(body));
        }
        ++i;
    }
    return html;
}

} // namespace MdRender
