// GENERATED from src/llm/literaturefinder.cpp — do not edit
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QXmlStreamReader>
#include <algorithm>

struct PaperInfo
{
    QString title;
    QStringList authors;
    int year = 0;
    QString venue;
    int citationCount = -1;
    int influentialCount = -1;
    QString abstract;
    QString pdfUrl;
    QString externalId;
    QString source;
};

namespace LitParse {
PaperInfo s2ItemToPaper(const QJsonObject &o)
{
    PaperInfo p;
    p.title = o.value(QStringLiteral("title")).toString().trimmed();
    p.year = o.value(QStringLiteral("year")).toInt(-1) < 0 ? 0 : o.value(QStringLiteral("year")).toInt();
    p.venue = o.value(QStringLiteral("venue")).toString().trimmed();
    p.citationCount = o.value(QStringLiteral("citationCount")).toInt(-1);
    p.influentialCount = o.value(QStringLiteral("influentialCitationCount")).toInt(-1);
    p.abstract = o.value(QStringLiteral("abstract")).toString().trimmed();
    p.externalId = o.value(QStringLiteral("paperId")).toString().trimmed();
    p.source = QStringLiteral("s2");
    const QJsonArray authors = o.value(QStringLiteral("authors")).toArray();
    for (const auto &a : authors) {
        const QString name = a.toObject().value(QStringLiteral("name")).toString().trimmed();
        if (!name.isEmpty())
            p.authors << name;
    }
    const QJsonObject oa = o.value(QStringLiteral("openAccessPdf")).toObject();
    p.pdfUrl = oa.value(QStringLiteral("url")).toString().trimmed();
    // externalIds.Arxiv 存在时优先用作展示 id（人类可读，入库文件名也用它）
    const QJsonObject ext = o.value(QStringLiteral("externalIds")).toObject();
    const QString arxivId = ext.value(QStringLiteral("ArXiv")).toString().trimmed();
    if (!arxivId.isEmpty())
        p.externalId = arxivId;
    return p;
}

QVector<PaperInfo> parseS2Response(const QByteArray &json)
{
    QVector<PaperInfo> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return out;
    // /paper/search 返回 {"data":[…]}；/paper/search/match 返回单对象——两种都认
    const QJsonArray data = doc.object().value(QStringLiteral("data")).toArray();
    if (!data.isEmpty()) {
        for (const auto &v : data)
            out << s2ItemToPaper(v.toObject());
    } else {
        out << s2ItemToPaper(doc.object());
    }
    // 无标题的条目（S2 偶发的空壳行）丢弃
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](const PaperInfo &p) { return p.title.isEmpty(); }),
              out.end());
    return out;
}

QVector<PaperInfo> parseArxivAtom(const QByteArray &xml)
{
    QVector<PaperInfo> out;
    QXmlStreamReader r(xml);
    PaperInfo cur;
    bool inEntry = false;
    QString arxivAbsUrl;
    while (!r.atEnd()) {
        if (!r.readNextStartElement())
            continue;
        const QString name = r.name().toString();
        if (name == QStringLiteral("entry")) {
            // 上一条 entry 收尾（feed 头部的顶层元素直接跳过）
            if (inEntry && !cur.title.isEmpty())
                out.append(cur);
            cur = PaperInfo();
            arxivAbsUrl.clear();
            inEntry = true;
            cur.source = QStringLiteral("arxiv");
            continue;
        }
        if (!inEntry)
            continue;
        if (name == QStringLiteral("title")) {
            // entry 内首个 title=论文标题（feed 顶层的 title 在 inEntry=false 时已跳过）
            if (cur.title.isEmpty())
                cur.title = r.readElementText().simplified();
            else
                r.skipCurrentElement();
        } else if (name == QStringLiteral("summary")) {
            cur.abstract = r.readElementText().simplified();
        } else if (name == QStringLiteral("author")) {
            while (r.readNextStartElement()) {
                if (r.name() == QStringLiteral("name")) {
                    const QString n = r.readElementText().trimmed();
                    if (!n.isEmpty())
                        cur.authors << n;
                } else {
                    r.skipCurrentElement();
                }
            }
        } else if (name == QStringLiteral("published")) {
            // "2021-06-01T…Z" → 年
            const QString ts = r.readElementText();
            cur.year = ts.mid(0, 4).toInt();
        } else if (name == QStringLiteral("id")) {
            arxivAbsUrl = r.readElementText(); // http://arxiv.org/abs/2106.12345v2
            // 取无版本号的 arXiv id 做外部标识
            const int slash = arxivAbsUrl.lastIndexOf(QLatin1Char('/'));
            if (slash >= 0) {
                QString id = arxivAbsUrl.mid(slash + 1);
                const int v = id.indexOf(QLatin1Char('v'));
                if (v > 0 && id.mid(v + 1).toInt() > 0)
                    id.truncate(v);
                cur.externalId = id;
            }
        } else if (name == QStringLiteral("link")) {
            // PDF 直链：<link rel="related" type="application/pdf" href="…"/>
            const QString type = r.attributes().value(QStringLiteral("type")).toString();
            const QString rel = r.attributes().value(QStringLiteral("rel")).toString();
            const QString href = r.attributes().value(QStringLiteral("href")).toString();
            if (type.contains(QStringLiteral("pdf")) || rel == QStringLiteral("related"))
                cur.pdfUrl = href;
            r.skipCurrentElement();
        } else {
            r.skipCurrentElement();
        }
    }
    if (inEntry && !cur.title.isEmpty())
        out.append(cur);
    // arXiv 无引用数概念：保持 -1（材料端标注"预印本元数据"）
    return out;
}

} // namespace LitParse
