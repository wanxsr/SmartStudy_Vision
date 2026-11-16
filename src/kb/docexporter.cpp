#include "docexporter.h"

#include "cardstore.h"
#include "docassetstore.h"
#include "framegrabber.h"
#include "historystore.h"
#include "knowledgestore.h"
#include "mindmap.h"
#include "mindmapstore.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QUrl>

namespace DocExport {

// ---- 纯函数区（不碰 Store/DB，供 tools/docexporter_selftest.sh 从源码抽取自测；
// ---- 2026-11-13 起收编进 DocExport 命名空间导出——知识文档迁移/派生刷新共用）----

// 时间戳标签：MM:SS / H:MM:SS（与卡片列表、Obsidian 导出同口径：小时位不补零）
QString tsLabel(qint64 ms)
{
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    const qint64 h = sec / 3600, m = (sec % 3600) / 60, s = sec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

// 单行化：模型产出的标题/关键词可能带换行，进 Markdown 标题/列表行会断行错位。
// 先把 "\r\n" 当一个整体替换，避免产生双空格。
QString singleLine(const QString &s)
{
    QString out = s;
    out.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    out.replace(QLatin1Char('\r'), QLatin1Char(' '));
    out.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return out.trimmed();
}

// 时间戳 → Obsidian/应用内同源跳转链接（zhiying:// 协议；videoName 为视频文件名，
// 与 ObsidianExport 同口径——协议解析端按文件名匹配，见 protocollink.cpp）
QString tsLink(qint64 ms, const QString &videoName)
{
    const QString enc = QString::fromUtf8(QUrl::toPercentEncoding(videoName));
    return QStringLiteral("[%1](zhiying://open?video=%2&t=%3)")
        .arg(tsLabel(ms), enc)
        .arg(qMax<qint64>(0, ms / 1000));
}

// 卡片类型名（与卡片面板同口径：分段卡用细分类型，答疑/断点用大类）
QString cardTypeLabel(const KnowledgeCard &card)
{
    if (card.type == KnowledgeCard::Qa)
        return QStringLiteral("答疑");
    if (card.type == KnowledgeCard::Breakpoint)
        return QStringLiteral("断点");
    return KnowledgeCard::subTypeName(card.subType);
}

// 导图节点树 → Markdown 缩进大纲（每层缩进 2 空格；叶子附时间戳链接）
void appendOutlineLines(const MindMap::Node &node, int depth, QStringList *out,
                        const QString &videoName)
{
    QString line = QString(depth * 2, QLatin1Char(' ')) + QStringLiteral("- ")
                   + singleLine(node.title);
    if (node.startMs >= 0)
        line += QStringLiteral(" %1").arg(tsLink(node.startMs, videoName));
    out->append(line);
    for (const MindMap::Node &c : node.children)
        appendOutlineLines(c, depth + 1, out, videoName);
}

// 单张卡片 → Markdown 小节：### [时间] 标题 + 元信息列表 + 摘要正文
QString cardToMarkdown(const KnowledgeCard &card, const QString &videoName)
{
    QString md;
    md += QStringLiteral("### %1 %2\n\n").arg(tsLink(card.startMs, videoName),
                                              singleLine(card.title));
    md += QStringLiteral("- 类型：%1\n").arg(cardTypeLabel(card));
    if (card.endMs > card.startMs)
        md += QStringLiteral("- 时间区间：%1 ~ %2\n")
                  .arg(tsLabel(card.startMs), tsLabel(card.endMs));
    if (!card.keywords.isEmpty()) {
        QStringList kws;
        for (const QString &k : card.keywords) {
            const QString kw = singleLine(k);
            if (!kw.isEmpty())
                kws << kw;
        }
        if (!kws.isEmpty())
            md += QStringLiteral("- 关键词：%1\n").arg(kws.join(QStringLiteral("、")));
    }
    md += QLatin1Char('\n');
    if (!card.summary.trimmed().isEmpty())
        md += card.summary.trimmed() + QStringLiteral("\n\n");
    // 详细讲解（卡片的知识主体）：与卡片面板详情同口径，紧跟摘要
    if (!card.detail.trimmed().isEmpty())
        md += card.detail.trimmed() + QStringLiteral("\n\n");
    return md;
}

// 知识点 → Markdown 索引行（术语加粗 + 别名 + 出处时间链接 + 片段）。
// 注意"[MM:SS]（来源）"不能用圆括号紧贴方括号——"[x](y)"会被 Markdown 当链接解析。
QString pointToMarkdown(const KnowledgePoint &p, const QString &videoName)
{
    QString line = QStringLiteral("- **%1**").arg(singleLine(p.term));
    if (!p.aliases.isEmpty()) {
        QStringList aliases;
        for (const QString &a : p.aliases) {
            const QString alias = singleLine(a);
            if (!alias.isEmpty())
                aliases << alias;
        }
        if (!aliases.isEmpty())
            line += QStringLiteral("（%1）").arg(aliases.join(QStringLiteral("/")));
    }
    if (p.startMs > 0)
        line += QStringLiteral(" %1").arg(tsLink(p.startMs, videoName));
    const QString snip = singleLine(p.snippet);
    if (!snip.isEmpty())
        line += QStringLiteral("：%1").arg(snip);
    return line;
}

// 关键画面节：每帧 = 图片（相对 thumbs/ 引用，导出时资源随拷）+ 说明行（时间戳链接）
QString keyframesToMd(const QVector<KeyframeItem> &items, const QString &videoName)
{
    QStringList blocks;
    for (const KeyframeItem &k : items) {
        if (k.thumb.trimmed().isEmpty())
            continue;
        QString md = QStringLiteral("![%1](thumbs/%2)\n")
                         .arg(singleLine(k.caption), k.thumb);
        md += QStringLiteral("%1 — %2\n").arg(tsLink(k.ms, videoName),
                                              singleLine(k.caption));
        blocks << md;
    }
    if (blocks.isEmpty())
        return QString();
    return blocks.join(QStringLiteral("\n")) + QStringLiteral("\n");
}

// 自测题节：Obsidian callout（question 题干 / success- 折叠答案）；
// 应用内 MdRender 同源渲染（题干正常、答案灰斜体）
QString quizToMd(const QVector<QuizItem> &items)
{
    QStringList blocks;
    for (int i = 0; i < items.size(); ++i) {
        const QuizItem &q = items.at(i);
        QString md = QStringLiteral("> [!question] 第%1题\n").arg(i + 1);
        for (const QString &line : q.question.split(QLatin1Char('\n')))
            if (!line.trimmed().isEmpty())
                md += QStringLiteral("> %1\n").arg(line);
        md += QStringLiteral("> [!success]- 答案\n");
        for (const QString &line : q.answer.split(QLatin1Char('\n')))
            if (!line.trimmed().isEmpty())
                md += QStringLiteral("> %1\n").arg(line);
        blocks << md;
    }
    if (blocks.isEmpty())
        return QString();
    return blocks.join(QStringLiteral("\n")) + QStringLiteral("\n");
}

} // namespace DocExport（纯函数区结束）

namespace DocExport {

Content buildDocument(const QString &videoPath)
{
    Content res;
    if (videoPath.isEmpty())
        return res;

    const QString videoName = QFileInfo(videoPath).fileName();

    // 文档头
    QString md;
    md += QStringLiteral("# %1 · 知识文档\n\n").arg(singleLine(videoName));
    md += QStringLiteral("- 来源视频：%1\n").arg(singleLine(videoName));
    md += QStringLiteral("- 更新时间：%1\n")
              .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    md += QStringLiteral("- 由知映 AI 助手生成：内容总结 + 知识卡片 + 知识点索引 + 关键画面 + 知识地图 + 自测题\n\n");

    bool has = false;

    // ---- 内容总结（size/mtime 新鲜度校验；视频变动过仍展示，但注明可能过时）----
    QString summary;
    qint64 size = 0, mtime = 0;
    if (HistoryStore::instance().summaryTextFor(videoPath, &summary, &size, &mtime)
        && !summary.trimmed().isEmpty()) {
        has = true;
        md += QStringLiteral("## 内容总结\n\n");
        const QFileInfo vf(videoPath);
        if (!vf.exists() || vf.size() != size
            || vf.lastModified().toMSecsSinceEpoch() != mtime)
            md += QStringLiteral("> 注：视频文件已变动，以下总结内容可能过时。\n\n");
        md += summary.trimmed() + QStringLiteral("\n\n");
    }

    // ---- 知识卡片（cardsFor 已按 start_ms 排序；总览卡不进文档——那是 Obsidian 导出的载体）----
    const QVector<KnowledgeCard> cards = CardStore::instance().cardsFor(videoPath);
    QVector<KnowledgeCard> docCards;
    for (const KnowledgeCard &c : cards)
        if (c.type != KnowledgeCard::Overview)
            docCards << c;
    if (!docCards.isEmpty()) {
        has = true;
        md += QStringLiteral("## 知识卡片（%1 张）\n\n").arg(docCards.size());
        for (const KnowledgeCard &c : docCards)
            md += cardToMarkdown(c, videoName);
    }

    // ---- 知识点索引（术语/别名/出处时间/片段；检索与跨视频跳转的原料）----
    const QVector<KnowledgePoint> points = KnowledgeStore::instance().pointsFor(videoPath);
    if (!points.isEmpty()) {
        has = true;
        md += QStringLiteral("## 知识点索引（%1 个）\n\n").arg(points.size());
        for (const KnowledgePoint &p : points)
            md += pointToMarkdown(p, videoName) + QLatin1Char('\n');
        md += QLatin1Char('\n');
    }

    // ---- 关键画面（AI 从断点候选帧里挑选的复习要点；图片相对 thumbs/ 引用）----
    QVector<KeyframeItem> keyframes;
    if (DocAssetStore::instance().getKeyframes(videoPath, &keyframes)) {
        const QString kfMd = keyframesToMd(keyframes, videoName);
        if (!kfMd.isEmpty()) {
            has = true;
            md += QStringLiteral("## 关键画面（AI 挑选）\n\n") + kfMd;
        }
    }

    // ---- 知识地图（AI 导图节点树 → 缩进大纲，叶子带时间戳可对照视频）----
    MindMap::Node root;
    if (MindMapStore::instance().get(videoPath, &root)) {
        has = true;
        md += QStringLiteral("## 知识地图（AI 导图）\n\n");
        QStringList lines;
        appendOutlineLines(root, 0, &lines, videoName);
        md += lines.join(QLatin1Char('\n')) + QStringLiteral("\n\n");
    }

    // ---- 自测题（按需生成；Obsidian 折叠答案 callout）----
    QVector<QuizItem> quiz;
    if (DocAssetStore::instance().getQuiz(videoPath, &quiz) && !quiz.isEmpty()) {
        has = true;
        md += QStringLiteral("## 自测题（%1 题）\n\n").arg(quiz.size()) + quizToMd(quiz);
    }

    res.hasContent = has;
    res.markdown = md;
    return res;
}

int exportKeyframeAssets(const QString &videoPath, const QString &mdDir)
{
    QVector<KeyframeItem> keyframes;
    if (!DocAssetStore::instance().getKeyframes(videoPath, &keyframes) || keyframes.isEmpty())
        return 0;
    const QString srcDir = FrameGrabber::thumbDirFor(videoPath);
    const QString dstDir = QDir(mdDir).filePath(QStringLiteral("thumbs"));
    if (!QDir().mkpath(dstDir))
        return 0;
    int copied = 0;
    for (const KeyframeItem &k : keyframes) {
        const QString src = QDir(srcDir).filePath(k.thumb);
        const QString dst = QDir(dstDir).filePath(k.thumb);
        if (QFile::exists(src) && !QFile::exists(dst) && QFile::copy(src, dst))
            ++copied;
    }
    return copied;
}

bool writeFile(const QString &filePath, const QString &markdown)
{
    if (filePath.isEmpty())
        return false;
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const QByteArray data = markdown.toUtf8();
    return f.write(data) == data.size();
}

} // namespace DocExport
