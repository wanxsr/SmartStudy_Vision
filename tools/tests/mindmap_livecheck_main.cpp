// 思维导图真实 API 往返校验：从 history.db 读该视频的真实材料（总结/知识点/卡片/断点），
// 用真实提示词构造请求体打真 GLM，再把模型输出喂回真实 parseLlmJson。
// 用法:
//   mindmap_livecheck.exe body  <videoName> <attempt>   → stdout 输出请求体 JSON
//   mindmap_livecheck.exe parse <videoName> <respFile>  → 解析响应里的 content 并跑真实解析
// 材料→MaterialLine 的组装复刻 buildMaterialLines（含同文/同名去重），ref 行号与 App 一致。
#include "mindmap_prompts_inline.h"

#include "../../src/kb/mindmap.cpp"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUrl>
#include <cstdio>
#include <cstring>

namespace {

struct MaterialLine {
    qint64 ms;
    QString text;
    int source;
};

// 提示词模板逐字复制自 mindmapgenerator.cpp buildPrompt 的 QStringLiteral
//（buildPrompt 形参是 MindMapGenerator::MaterialLine 无法直接抽取；模板漂移时以源码为准）
QString buildPromptFromLines(const QVector<MaterialLine> &lines, const QString &retryNote)
{
    QString body;
    body.reserve(lines.size() * 48);
    for (int i = 0; i < lines.size(); ++i)
        body += QStringLiteral("%1. %2\n").arg(i + 1).arg(lines.at(i).text);

    return QStringLiteral(
        "你是课堂视频的思维导图整理助手。下面是某节课的内容总结、知识点、知识卡片与断点"
        "（已按行编号）。请把这份材料整理成一张层级思维导图，严格输出一个 JSON 对象"
        "（不要 markdown 代码块、不要任何解释文字），格式：\n"
        "{\"title\":\"视频主题\",\"children\":[{\"title\":\"分支\","
        "\"children\":[{\"title\":\"要点\",\"ref\":12}]}]}\n"
        "规则：\n"
        "1. 顶层 title 是整节课的主题（不超过 10 字）；\n"
        "2. 顶层 children 是 3~6 个分支；每个分支 2~6 个子节点；子节点下可以再挂 1~3 个"
        "叶子；总层数（不含顶层）最多 3 层，用不满就少挂，不要为了凑层硬造；\n"
        "全部节点加起来不得超过 50 个——宁可精简，也绝不能因为节点太多把 JSON 写到一半；\n"
        "3. 叶子节点必须带 ref 字段 = 下面清单里真实存在的行号，指出这个要点来自哪一行；"
        "分支节点不带 ref；\n"
        "4. 所有 title 都要短（不超过 12 字），是提炼概括而不是照抄原句；\n"
        "5. 同名节点全图绝不允许重复：材料里同一概念/要点出现多少次都只建一个节点，"
        "只挑最典型的一个行号当 ref，其余出处直接舍弃；不要解释、不要注释；\n"
        "6. 逐行转写不是整理：先把材料归类成不同分支，每个分支只挑 2~6 个真正有信息量"
        "的要点做叶子；严禁把清单的每一行都机械变成一个叶子、严禁用「质心定义」「XX 概念」"
        "这类无信息量的词当标题；输出前检查每个 { 和 } 都正确配对；\n"
        "确实无法整理时只输出 {\"title\":\"无\"}。"
        "%1\n\n"
        "材料：\n%2").arg(retryNote, body);
}

QVector<MaterialLine> buildMaterial(const QString &summary,
                                    const QVector<QVector<QString>> &points, // {term, snippet, ms}
                                    const QVector<QVector<QString>> &cards,  // {type, title, summary, ms}
                                    const QVector<QPair<qint64, QString>> &clips,
                                    int maxLines)
{
    using namespace MindMapProbe;
    QVector<MaterialLine> lines;
    QSet<QString> seen;
    auto push = [&](qint64 ms, const QString &text, int source) {
        const QString t = text.simplified();
        if (t.isEmpty() || lines.size() >= maxLines)
            return;
        const QString key = t.toLower();
        if (seen.contains(key))
            return;
        seen.insert(key);
        lines << MaterialLine{ms, t, source};
    };
    const QStringList raw = summary.split(QLatin1Char('\n'));
    for (const QString &r : raw) {
        QString line = r.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const qint64 ms = takeTime(&line);
        line.remove(QStringLiteral("**"));
        while (!line.isEmpty() && QStringLiteral("*-+•").contains(line.at(0)))
            line.remove(0, 1);
        line.remove(listMarkerRe());
        line = line.trimmed();
        if (line.size() < 2)
            continue;
        push(ms < 0 ? 0 : ms, line, 1 /*Summary*/);
        if (lines.size() >= maxLines)
            return lines;
    }
    QSet<QString> seenTerms;
    for (const auto &p : points) {
        if (p.at(0).trimmed().isEmpty())
            continue;
        const QString termKey = p.at(0).trimmed().toLower();
        if (seenTerms.contains(termKey))
            continue;
        seenTerms.insert(termKey);
        QString text = p.at(0).trimmed();
        if (!p.at(1).trimmed().isEmpty() && p.at(1).trimmed() != text)
            text += QStringLiteral("：%1").arg(p.at(1).trimmed().left(60));
        push(p.at(2).toLongLong(), text, 2 /*Point*/);
    }
    QSet<QString> seenCardTitles;
    for (const auto &c : cards) {
        if (c.at(0).toInt() != 1 /*Segment*/ || c.at(1).trimmed().isEmpty())
            continue;
        const QString cardKey = c.at(1).trimmed().toLower();
        if (seenCardTitles.contains(cardKey))
            continue;
        seenCardTitles.insert(cardKey);
        QString text = QStringLiteral("卡片｜%1").arg(c.at(1).trimmed());
        if (!c.at(2).trimmed().isEmpty())
            text += QStringLiteral("：%1").arg(c.at(2).trimmed().left(120));
        push(c.at(3).toLongLong(), text, 3 /*Card*/);
    }
    QSet<QString> seenClipLabels;
    for (const auto &cl : clips) {
        const QString label = cl.second.trimmed();
        if (label.isEmpty())
            continue;
        const QString labelKey = label.toLower();
        if (seenClipLabels.contains(labelKey))
            continue;
        seenClipLabels.insert(labelKey);
        push(cl.first, QStringLiteral("断点｜%1").arg(label), 4 /*Clip*/);
    }
    return lines;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 4) {
        printf("用法: mindmap_livecheck body <videoName> <attempt> | parse <videoName> <respFile>\n");
        return 2;
    }
    const QString mode = QString::fromLocal8Bit(argv[1]);
    const QString videoName = QString::fromLocal8Bit(argv[2]);

    const QString dbPath = qEnvironmentVariable("ZHIYING_DB");
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"));
    db.setDatabaseName(dbPath);
    if (!db.open()) {
        printf("[FATAL] 打不开数据库 %s：%s\n", qPrintable(dbPath),
               qPrintable(db.lastError().text()));
        return 1;
    }
    QSqlQuery q;
    q.prepare(QStringLiteral("SELECT summary_text FROM summary WHERE path LIKE :p"));
    q.bindValue(QStringLiteral(":p"), QStringLiteral("%") + videoName + QStringLiteral("%"));
    QString summary;
    if (q.exec() && q.next())
        summary = q.value(0).toString();
    q.prepare(QStringLiteral("SELECT term, snippet, start_ms FROM knowledge_point WHERE path LIKE :p"));
    q.bindValue(QStringLiteral(":p"), QStringLiteral("%") + videoName + QStringLiteral("%"));
    QVector<QVector<QString>> points;
    if (q.exec())
        while (q.next())
            points << QVector<QString>{q.value(0).toString(), q.value(1).toString(),
                                       QString::number(q.value(2).toLongLong())};
    q.prepare(QStringLiteral("SELECT type, title, summary, start_ms FROM knowledge_card WHERE path LIKE :p"));
    q.bindValue(QStringLiteral(":p"), QStringLiteral("%") + videoName + QStringLiteral("%"));
    QVector<QVector<QString>> cards;
    if (q.exec())
        while (q.next())
            cards << QVector<QString>{QString::number(q.value(0).toInt()), q.value(1).toString(),
                                      q.value(2).toString(),
                                      QString::number(q.value(3).toLongLong())};
    q.prepare(QStringLiteral("SELECT clips_json FROM clips WHERE path LIKE :p"));
    q.bindValue(QStringLiteral(":p"), QStringLiteral("%") + videoName + QStringLiteral("%"));
    QVector<QPair<qint64, QString>> clips;
    if (q.exec() && q.next()) {
        const QJsonArray arr = QJsonDocument::fromJson(q.value(0).toString().toUtf8()).array();
        for (const QJsonValue &v : arr) {
            const QJsonObject o = v.toObject();
            clips << qMakePair(qint64(o.value(QStringLiteral("startMs")).toDouble()),
                               o.value(QStringLiteral("label")).toString());
        }
    }
    printf("==> 材料：总结 %d 字，知识点 %d，卡片 %d，断点 %d\n",
           int(summary.size()), int(points.size()), int(cards.size()), int(clips.size()));

    const QVector<MaterialLine> lines =
        buildMaterial(summary, points, cards, clips, 120 /*App 同款上限*/);

    if (mode == QStringLiteral("body")) {
        QString retryNote;
        const int attempt = QString::fromLocal8Bit(argv[3]).toInt();
        if (attempt > 0)
            retryNote = QStringLiteral(
                            "\n6. 上一次整理不合格（分支过少（仅 1 个一级分支））。请重新整理："
                            "把材料的不同部分归纳进不同分支，建立两级以上层级；每个叶子都带"
                            "真实存在的 ref 行号，覆盖材料从头到尾的各个部分。");
        const QString prompt = buildPromptFromLines(lines, retryNote);
        QJsonObject req;
        req.insert(QStringLiteral("model"),
                   qEnvironmentVariableIsSet("ZHIYING_MODEL")
                       ? QString::fromLocal8Bit(qgetenv("ZHIYING_MODEL"))
                       : QStringLiteral("glm-4-flash-250414"));
        req.insert(QStringLiteral("temperature"), 0.6);
        req.insert(QStringLiteral("presence_penalty"), 0.8);
        req.insert(QStringLiteral("max_tokens"), 4000);
        req.insert(QStringLiteral("stream"), false);
        req.insert(QStringLiteral("messages"),
                   QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                          {QStringLiteral("content"), prompt}}});
        printf("%s\n", QJsonDocument(req).toJson(QJsonDocument::Compact).constData());
        fprintf(stderr, "[材料 %d 行，请求体已输出到 stdout]\n", int(lines.size()));
        return 0;
    }

    // parse 模式：读响应文件，取 content，跑真实解析
    QFile f(QString::fromLocal8Bit(argv[3]));
    if (!f.open(QIODevice::ReadOnly)) {
        printf("[FATAL] 打不开响应文件\n");
        return 1;
    }
    const QJsonObject resp = QJsonDocument::fromJson(f.readAll()).object();
    const QString content = resp.value(QStringLiteral("choices"))
                                .toArray().at(0).toObject()
                                .value(QStringLiteral("message")).toObject()
                                .value(QStringLiteral("content")).toString();
    const QString finish = resp.value(QStringLiteral("choices"))
                               .toArray().at(0).toObject()
                               .value(QStringLiteral("finish_reason")).toString();
    printf("==> finish_reason=%s len=%d\n", qPrintable(finish), int(content.size()));
    QFile raw(QStringLiteral("mindmap_raw.txt"));
    if (raw.open(QIODevice::WriteOnly | QIODevice::Truncate))
        raw.write(content.toUtf8());
    MindMap::Node root;
    const bool ok = MindMap::parseLlmJson(content, MindMap::RefResolver(), &root);
    printf("==> parseLlmJson = %s\n", ok ? "OK" : "FAIL");
    if (ok)
        printf("    title=%s 一级分支 %d 节点 %d\n", qPrintable(root.title),
               int(root.children.size()), MindMap::nodeCount(root));
    return ok ? 0 : 1;
}
