#include "obsidianexporter.h"

#include "cardstore.h"
#include "logger.h"
#include "settingsdialog.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <algorithm>

namespace {

// 文件名/目录名净化：去掉 Windows 非法字符与首尾点空格，空白折叠成下划线
QString sanitizeFilePart(const QString &in)
{
    QString s;
    s.reserve(in.size());
    for (const QChar c : in) {
        if (QStringLiteral("\\/:*?\"<>|").contains(c) || c.isSpace() || c.category() == QChar::Other_Control)
            s += QLatin1Char('_');
        else
            s += c;
    }
    while (s.startsWith(QLatin1Char('.')))
        s.remove(0, 1);
    while (s.endsWith(QLatin1Char('.')))
        s.chop(1);
    while (s.startsWith(QLatin1Char('_')))
        s.remove(0, 1);
    s = s.trimmed();
    return s.left(60);
}

// 时间戳（frontmatter 用，MM:SS / HH:MM:SS）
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

// 文件名前缀恒用 HH-MM-SS（补零；超过 1 小时的视频也要保持唯一与按时间排序）
QString fileStamp(qint64 ms)
{
    const qint64 sec = qMax<qint64>(0, ms / 1000);
    return QStringLiteral("%1-%2-%3")
        .arg(sec / 3600, 2, 10, QLatin1Char('0'))
        .arg((sec % 3600) / 60, 2, 10, QLatin1Char('0'))
        .arg(sec % 60, 2, 10, QLatin1Char('0'));
}

// YAML 双引号标量：内嵌引号与反斜杠转义（标题/关键词来自模型输出，字符不可控）
QString yamlStr(const QString &s)
{
    QString out = s;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QStringLiteral("\"%1\"").arg(out);
}

// Obsidian 标签：去 #、空白折叠为下划线（标签不能含空格与 #）
QString tagify(const QString &kw)
{
    QString s;
    for (const QChar c : kw) {
        if (c == QLatin1Char('#') || c.isSpace())
            s += QLatin1Char('_');
        else
            s += c;
    }
    return s;
}

QString sha1Hex(const QString &s)
{
    return QString::fromUtf8(
        QCryptographicHash::hash(s.toUtf8(), QCryptographicHash::Sha1).toHex());
}

bool writeFileAtomic(const QString &absPath, const QString &content)
{
    const QString part = absPath + QStringLiteral(".part");
    QFile f(part);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (f.write(content.toUtf8()) < 0) {
        f.close();
        QFile::remove(part);
        return false;
    }
    f.close();
    QFile::remove(absPath); // 覆盖写（Windows 上 rename 到已存在目标会失败，先删）
    return QFile::rename(part, absPath);
}

QString cardTypeForFrontmatter(const KnowledgeCard &c)
{
    // Segment 卡用细分类型（summary/keypoint/...），其余用大类
    if (c.type == KnowledgeCard::Segment && !c.subType.isEmpty())
        return c.subType;
    if (c.type == KnowledgeCard::Qa)
        return QStringLiteral("qa");
    if (c.type == KnowledgeCard::Breakpoint)
        return QStringLiteral("breakpoint");
    return QStringLiteral("summary");
}

// 关联卡片：摘要正文里提到了其他卡片的【标题】（≥2 字）→ 自动生成指向其文件的 wiki 链接。
// 注意匹配的是标题不是文件名——摘要里不会出现"HH-MM-SS_标题"这种带前缀的文件名。
QStringList relatedLinks(int cardIndex, const QVector<KnowledgeCard> &cards,
                         const QVector<QString> &fileNames)
{
    QStringList out;
    const KnowledgeCard &card = cards.at(cardIndex);
    for (int i = 0; i < cards.size(); ++i) {
        if (i == cardIndex)
            continue;
        const QString &title = cards.at(i).title;
        if (title.length() < 2)
            continue;
        if (card.summary.contains(title, Qt::CaseInsensitive)
            || card.detail.contains(title, Qt::CaseInsensitive)) {
            const QString link = fileNames.at(i);
            if (!out.contains(link))
                out << link;
        }
        if (out.size() >= 8)
            break;
    }
    return out;
}

QString buildCardMarkdown(int cardIndex, const QVector<KnowledgeCard> &cards,
                          const QString &videoBase, const QVector<QString> &fileNames,
                          const QString &thumbRel)
{
    const KnowledgeCard &card = cards.at(cardIndex);
    QString md;
    md += QStringLiteral("---\n");
    md += QStringLiteral("title: %1\n").arg(yamlStr(card.title));
    md += QStringLiteral("type: %1\n").arg(cardTypeForFrontmatter(card));
    md += QStringLiteral("timestamp: %1\n").arg(tsLabel(card.startMs));
    QStringList kws;
    for (const QString &k : card.keywords)
        kws << yamlStr(k);
    md += QStringLiteral("keywords: [%1]\n").arg(kws.join(QStringLiteral(", ")));
    md += QStringLiteral("source: %1\n").arg(yamlStr(videoBase));
    md += QStringLiteral("card_id: %1\n").arg(card.id);
    md += QStringLiteral("created: %1\n")
              .arg(QDateTime::fromMSecsSinceEpoch(card.createdAt).toString(Qt::ISODate));
    md += QStringLiteral("---\n\n");

    md += QStringLiteral("# %1\n\n").arg(card.title);
    // 卡片配图（断点帧缩略图，已随导出拷进 Vault 的 thumbs/，相对路径 Obsidian 可渲染）
    if (!thumbRel.isEmpty())
        md += QStringLiteral("![画面截图](%1)\n\n").arg(thumbRel);
    if (!card.summary.isEmpty())
        md += card.summary + QStringLiteral("\n\n");
    // 详细讲解（卡片的知识主体）：Obsidian 笔记正文与面板详情同口径
    if (!card.detail.isEmpty())
        md += card.detail + QStringLiteral("\n\n");

    if (!card.keywords.isEmpty()) {
        md += QStringLiteral("## 关键内容\n\n");
        for (const QString &k : card.keywords)
            md += QStringLiteral("- %1\n").arg(k);
        md += QLatin1Char('\n');
    }

    const QStringList related = relatedLinks(cardIndex, cards, fileNames);
    if (!related.isEmpty()) {
        md += QStringLiteral("## 关联卡片\n\n");
        for (const QString &r : related)
            md += QStringLiteral("- [[%1]]\n").arg(r);
        md += QLatin1Char('\n');
    }

    if (!card.keywords.isEmpty()) {
        md += QStringLiteral("## 标签\n\n");
        for (const QString &k : card.keywords)
            md += QStringLiteral("#%1 ").arg(tagify(k));
        md += QStringLiteral("\n\n");
    }

    const QString videoEnc =
        QString::fromUtf8(QUrl::toPercentEncoding(videoBase));
    md += QStringLiteral("## 视频跳转\n\n");
    md += QStringLiteral("[点击跳转到视频 %1](zhiying://open?video=%2&t=%3)\n")
              .arg(tsLabel(card.startMs))
              .arg(videoEnc)
              .arg(card.startMs / 1000);
    return md;
}

} // namespace

namespace ObsidianExport {

bool configured()
{
    return !AppSettings::obsidianVault().isEmpty();
}

QString vaultPath()
{
    return AppSettings::obsidianVault();
}

QString appFolderName()
{
    return QStringLiteral("知映");
}

Result exportVideo(const QString &videoPath)
{
    Result res;
    const QString vault = AppSettings::obsidianVault();
    if (vault.isEmpty() || videoPath.isEmpty()) {
        res.errors << QStringLiteral("未设置 Markdown 笔记库目录（设置 → 知识卡片）");
        return res;
    }
    const QVector<KnowledgeCard> cards = CardStore::instance().cardsFor(videoPath);
    if (cards.isEmpty()) {
        res.errors << QStringLiteral("该视频还没有知识卡片，请先生成");
        return res;
    }

    const QString videoBase = QFileInfo(videoPath).completeBaseName();
    const QString course = sanitizeFilePart(videoBase);
    const QString appDir = vault + QLatin1Char('/') + appFolderName();
    const QString courseDir = appDir + QLatin1Char('/') + course;
    if (!QDir().mkpath(courseDir)) {
        res.errors << QStringLiteral("无法创建课程目录：%1").arg(courseDir);
        return res;
    }

    // 先给每张卡定位最终文件名（标题重复时追加序号），供关联链接与增量写共用
    QVector<QString> fileNames(cards.size());
    QSet<QString> used;
    for (int i = 0; i < cards.size(); ++i) {
        QString name = QStringLiteral("%1_%2").arg(fileStamp(cards.at(i).startMs),
                                                   sanitizeFilePart(cards.at(i).title));
        if (name.isEmpty())
            name = fileStamp(cards.at(i).startMs);
        QString candidate = name;
        int n = 2;
        while (used.contains(candidate.toLower()))
            candidate = QStringLiteral("%1-%2").arg(name).arg(n++);
        used.insert(candidate.toLower());
        fileNames[i] = candidate;
    }

    // 增量：先清理"卡片已删除"的导出文件（清单里有、库里没有）
    QSet<int> aliveIds;
    for (const KnowledgeCard &c : cards)
        aliveIds.insert(c.id);
    const QVector<CardManifestEntry> manifest = CardStore::instance().manifestFor(videoPath);
    for (const CardManifestEntry &e : manifest) {
        if (aliveIds.contains(e.cardId))
            continue;
        if (QFile::exists(vault + QLatin1Char('/') + e.relPath)) {
            if (QFile::remove(vault + QLatin1Char('/') + e.relPath))
                ++res.removed;
            else
                res.errors << QStringLiteral("删除过期文件失败：%1").arg(e.relPath);
        }
        CardStore::instance().removeManifest(e.cardId);
    }

    // 逐卡增量写（内容指纹没变且文件在 → 跳过；文件名变了 → 清旧文件）
    for (int i = 0; i < cards.size(); ++i) {
        const KnowledgeCard &c = cards.at(i);
        // 配图：缩略图拷进 Vault 的 thumbs/（按 card_id 命名，稳定不重复拷）
        QString thumbRel;
        if (!c.thumbPath.isEmpty() && QFile::exists(c.thumbPath)) {
            const QString thumbsDir = courseDir + QStringLiteral("/thumbs");
            if (QDir().mkpath(thumbsDir)) {
                const QString thumbName = QStringLiteral("card_%1.jpg").arg(c.id);
                const QString thumbAbs = thumbsDir + QLatin1Char('/') + thumbName;
                if (!QFile::exists(thumbAbs))
                    QFile::copy(c.thumbPath, thumbAbs);
                if (QFile::exists(thumbAbs))
                    thumbRel = QStringLiteral("thumbs/%1").arg(thumbName);
            }
        }
        const QString relPath =
            QStringLiteral("%1/%2/%3.md").arg(appFolderName(), course, fileNames.at(i));
        const QString content = buildCardMarkdown(i, cards, videoBase, fileNames, thumbRel);
        const QString hash = sha1Hex(content);

        // 找旧清单：文件名变了先删旧文件（标题改名/时间变化的卡片不留孤儿）
        QString oldRel;
        for (const CardManifestEntry &e : manifest) {
            if (e.cardId == c.id) {
                oldRel = e.relPath;
                break;
            }
        }
        if (!oldRel.isEmpty() && oldRel != relPath
            && QFile::exists(vault + QLatin1Char('/') + oldRel)) {
            QFile::remove(vault + QLatin1Char('/') + oldRel);
            CardStore::instance().removeManifest(c.id);
        }

        const QString abs = vault + QLatin1Char('/') + relPath;
        if (!oldRel.isEmpty() && oldRel == relPath && QFile::exists(abs)) {
            QFile f(abs);
            if (f.open(QIODevice::ReadOnly)
                && sha1Hex(QString::fromUtf8(f.readAll())) == hash) {
                ++res.skipped; // 内容没变：不重写（保住用户在 Obsidian 里的勾选/微调）
                continue;
            }
        }
        if (!writeFileAtomic(abs, content)) {
            res.errors << QStringLiteral("写入失败：%1").arg(relPath);
            continue;
        }
        CardStore::instance().setManifest(c.id, relPath, hash);
        // 新写/重写：以清单里是否已有同路径区分（新路径的重写算 written 更直观）
        if (oldRel.isEmpty())
            ++res.written;
        else
            ++res.updated;
    }

    // 孤儿清理：重新生成卡片（分段卡整批替换）/改名/删除后，课程目录里会残留
    // 上一批导出的旧文件名。扫描课程目录里符合本程序命名规律的笔记，凡不在当前
    // 期望集合里的一并删掉（用户的非规范命名文件不动）。缩略图同理（按 card_id 命名）。
    {
        QSet<QString> expected;
        for (const QString &n : fileNames)
            expected.insert(n + QStringLiteral(".md"));
        expected.insert(course + QStringLiteral("_总览.md")); // 总览是本程序文件，绝不误删
        static const QRegularExpression oursPat(
            QStringLiteral("^\\d{1,2}-\\d{2}-\\d{2}_.+\\.md$"));
        QDir courseDirObj(courseDir);
        for (const QFileInfo &fi :
             courseDirObj.entryInfoList({QStringLiteral("*.md")}, QDir::Files)) {
            if (expected.contains(fi.fileName()))
                continue;
            if (!oursPat.match(fi.fileName()).hasMatch())
                continue; // 不像本程序导出的文件：绝不碰
            // 内容二次确认：本程序导出的卡片 frontmatter 一定含 card_id: 键——
            // 用户自己的日期式命名笔记（如 10-11-30_会议.md）即便落在课程目录也绝不动
            bool ours = false;
            {
                QFile f(fi.absoluteFilePath());
                if (f.open(QIODevice::ReadOnly))
                    ours = f.read(512).contains(QByteArrayLiteral("card_id:"));
            }
            if (!ours)
                continue;
            if (QFile::remove(fi.absoluteFilePath()))
                ++res.removed;
            else
                res.errors << QStringLiteral("清理孤儿文件失败：%1").arg(fi.fileName());
        }
        // 缩略图孤儿：card_<id>.jpg 中 id 不在当前卡片集合的清掉
        QSet<QString> aliveThumbIds;
        for (const KnowledgeCard &c : cards)
            aliveThumbIds.insert(QStringLiteral("card_%1.jpg").arg(c.id));
        QDir thumbsObj(courseDir + QStringLiteral("/thumbs"));
        if (thumbsObj.exists()) {
            for (const QFileInfo &fi :
                 thumbsObj.entryInfoList({QStringLiteral("card_*.jpg")}, QDir::Files)) {
                if (aliveThumbIds.contains(fi.fileName()))
                    continue;
                QFile::remove(fi.absoluteFilePath());
            }
        }
    }

    // 课程总览：固定路径整文件对比，卡片集合没变就不动（保住用户的学习进度勾选）
    QString overview;
    overview += QStringLiteral("---\n");
    overview += QStringLiteral("title: %1\n").arg(yamlStr(course));
    overview += QStringLiteral("type: course_overview\n");
    overview += QStringLiteral("video: %1\n").arg(yamlStr(videoBase));
    qint64 lastEnd = 0;
    for (const KnowledgeCard &c : cards)
        lastEnd = qMax(lastEnd, c.endMs);
    overview += QStringLiteral("duration: %1\n").arg(tsLabel(lastEnd));
    overview += QStringLiteral("cards: %1\n").arg(cards.size());
    overview += QStringLiteral("created: %1\n")
                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd")));
    overview += QStringLiteral("---\n\n");
    overview += QStringLiteral("# %1\n\n").arg(course);

    // 课程摘要：各卡摘要按时序拼接（纯本地组稿，导出不依赖网络）
    QString digest;
    for (const KnowledgeCard &c : cards) {
        if (c.summary.trimmed().isEmpty())
            continue;
        if (!digest.isEmpty())
            digest += QStringLiteral("；");
        digest += c.summary.trimmed();
        if (digest.size() > 400)
            break;
    }
    if (!digest.isEmpty())
        overview += QStringLiteral("## 课程摘要\n\n%1\n\n").arg(digest);

    overview += QStringLiteral("## 知识卡片\n\n");
    const QVector<QPair<QString, QString>> sections{
        {QStringLiteral("summary"), QStringLiteral("章节总结")},
        {QStringLiteral("keypoint"), QStringLiteral("重点")},
        {QStringLiteral("concept"), QStringLiteral("概念")},
        {QStringLiteral("formula"), QStringLiteral("公式")},
        {QStringLiteral("example"), QStringLiteral("例题")},
        {QStringLiteral("qa"), QStringLiteral("答疑")},
    };
    for (const auto &sec : sections) {
        QStringList lines;
        for (int i = 0; i < cards.size(); ++i) {
            const KnowledgeCard &c = cards.at(i);
            const QString t = cardTypeForFrontmatter(c);
            if (t != sec.first)
                continue;
            lines << QStringLiteral("- [[%1]]").arg(fileNames.at(i));
        }
        if (!lines.isEmpty()) {
            overview += QStringLiteral("### %1\n").arg(sec.second);
            for (const QString &l : lines)
                overview += l + QLatin1Char('\n');
            overview += QLatin1Char('\n');
        }
    }

    overview += QStringLiteral("## 学习进度\n\n");
    for (int i = 0; i < cards.size(); ++i)
        overview += QStringLiteral("- [ ] [[%1]]\n").arg(fileNames.at(i));
    overview += QLatin1Char('\n');

    // 关键词：跨卡词频统计，取前 20
    QHash<QString, int> freq;
    for (const KnowledgeCard &c : cards)
        for (const QString &k : c.keywords)
            freq[k] += 1;
    QVector<QPair<QString, int>> ranked;
    for (auto it = freq.constBegin(); it != freq.constEnd(); ++it)
        ranked << qMakePair(it.key(), it.value());
    std::sort(ranked.begin(), ranked.end(),
              [](const QPair<QString, int> &a, const QPair<QString, int> &b) {
                  if (a.second != b.second)
                      return a.second > b.second;
                  return a.first < b.first;
              });
    if (!ranked.isEmpty()) {
        overview += QStringLiteral("## 关键词\n\n");
        for (int i = 0; i < qMin(20, ranked.size()); ++i)
            overview += QStringLiteral("#%1 ").arg(tagify(ranked.at(i).first));
        overview += QLatin1Char('\n');
    }

    const QString overviewRel =
        QStringLiteral("%1/%2_%3.md").arg(appFolderName(), course, QStringLiteral("总览"));
    const QString overviewAbs = vault + QLatin1Char('/') + overviewRel;
    QByteArray existing;
    {
        QFile f(overviewAbs);
        if (f.open(QIODevice::ReadOnly))
            existing = f.readAll();
    }
    if (existing != overview.toUtf8()) {
        if (writeFileAtomic(overviewAbs, overview))
            ++res.updated;
        else
            res.errors << QStringLiteral("写入失败：%1").arg(overviewRel);
    } else {
        ++res.skipped;
    }

    return res;
}

int purgeFiles(const QString &videoPath)
{
    const QString vault = AppSettings::obsidianVault();
    if (vault.isEmpty() || videoPath.isEmpty())
        return 0;
    int removed = 0;
    const QString course = sanitizeFilePart(QFileInfo(videoPath).completeBaseName());
    const QString appDir = vault + QLatin1Char('/') + appFolderName();
    const QString courseAbsDir = appDir + QLatin1Char('/') + course;

    // 课程目录里凡符合本程序命名规律的笔记全部清掉——不依赖导出清单：
    // "重新生成卡片（整批替换，旧清单行已删）后未再导出就移除课程"的场景，
    // 上一批导出的旧文件只存在于目录里，扫目录才兜得住
    static const QRegularExpression oursPat(
        QStringLiteral("^\\d{1,2}-\\d{2}-\\d{2}_.+\\.md$"));
    const QDir courseDirObj(courseAbsDir);
    if (courseDirObj.exists()) {
        for (const QFileInfo &fi :
             courseDirObj.entryInfoList({QStringLiteral("*.md")}, QDir::Files)) {
            if (!oursPat.match(fi.fileName()).hasMatch())
                continue; // 不像本程序导出的文件：绝不碰
            // 内容二次确认（与 exportVideo 孤儿清理同一双保险）：本程序导出的卡片
            // frontmatter 一定含 card_id: 键——用户自己的日期式命名笔记
            //（如 10-11-30_会议.md）即便落在课程目录也绝不动
            bool ours = false;
            {
                QFile f(fi.absoluteFilePath());
                if (f.open(QIODevice::ReadOnly))
                    ours = f.read(512).contains(QByteArrayLiteral("card_id:"));
            }
            if (!ours)
                continue;
            if (QFile::remove(fi.absoluteFilePath()))
                ++removed;
        }
    }
    // 清单在册的文件（relPath 可能不在课程目录命名内，逐条兜底删）+ 清单行
    for (const CardManifestEntry &e : CardStore::instance().manifestFor(videoPath)) {
        const QString abs = vault + QLatin1Char('/') + e.relPath;
        if (QFile::exists(abs) && QFile::remove(abs))
            ++removed;
        CardStore::instance().removeManifest(e.cardId);
    }
    // 总览文件（无清单行，按固定规则推路径）
    const QString overviewAbs =
        appDir + QLatin1Char('/') + course + QStringLiteral("_总览.md");
    if (QFile::exists(overviewAbs) && QFile::remove(overviewAbs))
        ++removed;
    // 缩略图目录整目录删（都在本程序命名下）
    QDir(courseAbsDir + QStringLiteral("/thumbs")).removeRecursively();
    // 孤儿清单行（指向已被整批替换掉的旧卡片）：无卡片引用即无意义，全库一并清
    CardStore::instance().removeOrphanManifests();
    // 课程目录空了就删掉（目录里还剩用户自己的文件则保留，不递归）
    QDir(appDir).rmdir(course);
    return removed;
}

} // namespace ObsidianExport
