#include "literaturefinder.h"

#include "llmutils.h"
#include "logger.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QUrl>
#include <QUrlQuery>
#include <QXmlStreamReader>
#include <algorithm>

// ---------------------------------------------------------------------------
// 响应解析纯函数（自测抽取区——勿混入非解析逻辑）
// ---------------------------------------------------------------------------

namespace LitParse {

namespace {

// S2 响应里单条论文对象 → PaperInfo（缺字段留空/负值，不补默认值防编造）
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

} // namespace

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

// ---------------------------------------------------------------------------
// 组件本体
// ---------------------------------------------------------------------------

namespace {

constexpr int kS2TimeoutMs = 20000;   // S2 匿名池高峰偏慢，20s 足够
constexpr int kDownloadTimeoutMs = 120000; // PDF 数 MB，放宽

// S2 检索/匹配要取的字段（单字符串逗号分隔——文档明确不要多值参数）
QString s2FieldsParam()
{
    return QStringLiteral("title,year,venue,citationCount,influentialCitationCount,"
                          "abstract,authors.name,externalIds,openAccessPdf");
}

// 文件名清洗：去掉路径分隔/Windows 非法字符，压空白，限长
QString sanitizeFileName(const QString &raw)
{
    QString s = raw.simplified();
    s.remove(QLatin1Char('/')).remove(QLatin1Char('\\')).remove(QLatin1Char(':'))
        .remove(QLatin1Char('*')).remove(QLatin1Char('?')).remove(QLatin1Char('"'))
        .remove(QLatin1Char('<')).remove(QLatin1Char('>')).remove(QLatin1Char('|'));
    if (s.size() > 60)
        s.truncate(60);
    return s;
}

} // namespace

LiteratureFinder::LiteratureFinder(QObject *parent)
    : QObject(parent)
{
}

LiteratureFinder::~LiteratureFinder()
{
    stop();
}

QNetworkAccessManager *LiteratureFinder::nam()
{
    if (!m_nam)
        m_nam = new QNetworkAccessManager(this); // GUI 线程专用（构造/使用同线程）
    return m_nam;
}

void LiteratureFinder::stop()
{
    ++m_generation;
    m_busy = false;
    if (m_reply) {
        LlmUtils::cancelReply(m_reply); // 静默取消；对象由 LlmUtils deleteLater
        m_reply = nullptr;
    }
    // 半截下载放弃：QSaveFile 不 commit 即丢弃临时文件
    if (m_saveFile) {
        delete m_saveFile;
        m_saveFile = nullptr;
    }
}

void LiteratureFinder::searchAsync(const QString &query, int limit)
{
    if (query.trimmed().isEmpty())
        return;
    if (m_busy) {
        emit failed(QStringLiteral("已有文献任务在跑"));
        return;
    }
    m_busy = true;
    startS2Search(query, limit);
}

void LiteratureFinder::startS2Search(const QString &query, int limit)
{
    const int gen = ++m_generation;
    QUrl url(QStringLiteral("https://api.semanticscholar.org/graph/v1/paper/search"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("query"), query);
    q.addQueryItem(QStringLiteral("fields"), s2FieldsParam());
    q.addQueryItem(QStringLiteral("limit"), QString::number(qBound(1, limit, 20)));
    url.setQuery(q);

    emit stateChanged(QStringLiteral("检索文献…（Semantic Scholar）"));
    QNetworkRequest req(url);
    req.setTransferTimeout(kS2TimeoutMs);
    m_reply = nam()->get(req);
    connect(m_reply, &QNetworkReply::finished, this, [this, gen, query, limit]() {
        if (gen != m_generation.load()) {
            m_reply = nullptr;
            return; // 已被 stop()/新任务作废
        }
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString errText = reply->errorString();
        reply->deleteLater();

        const auto finishArxiv = [this, gen, query, limit]() { startArxivSearch(query, limit); };
        if (status != 200) {
            Logger::instance().warn(
                QStringLiteral("S2 检索失败(HTTP %1)：回退 arXiv").arg(status));
            finishArxiv();
            return;
        }
        const QVector<PaperInfo> papers = LitParse::parseS2Response(body);
        if (papers.isEmpty()) {
            Logger::instance().warn(QStringLiteral("S2 检索无结果或解析失败：回退 arXiv"));
            finishArxiv();
            return;
        }
        m_busy = false;
        emit searchFinished(query, papers, QStringLiteral("s2"));
        Q_UNUSED(errText);
    });
}

void LiteratureFinder::startArxivSearch(const QString &query, int limit)
{
    const int gen = ++m_generation;
    QUrl url(QStringLiteral("http://export.arxiv.org/api/query"));
    QUrlQuery q;
    // arXiv 查询语法：all:<term>，词组引号包裹；多条词用 AND 连接由 arXiv 服务端处理
    q.addQueryItem(QStringLiteral("search_query"), QStringLiteral("all:%1").arg(query));
    q.addQueryItem(QStringLiteral("max_results"), QString::number(qBound(1, limit, 20)));
    q.addQueryItem(QStringLiteral("sortBy"), QStringLiteral("relevance"));
    url.setQuery(q);

    emit stateChanged(QStringLiteral("检索文献…（arXiv 回退）"));
    QNetworkRequest req(url);
    req.setTransferTimeout(kS2TimeoutMs);
    m_reply = nam()->get(req);
    connect(m_reply, &QNetworkReply::finished, this, [this, gen, query]() {
        if (gen != m_generation.load()) {
            m_reply = nullptr;
            return;
        }
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();

        m_busy = false;
        if (status != 200) {
            emit failed(QStringLiteral("文献检索失败：Semantic Scholar 不可用（HTTP %1）且 arXiv 回退也失败"
                                       "（请检查网络）")
                            .arg(status));
            return;
        }
        const QVector<PaperInfo> papers = LitParse::parseArxivAtom(body);
        if (papers.isEmpty()) {
            emit failed(QStringLiteral("没有检索到相关文献（两个数据源均无结果）"));
            return;
        }
        emit searchFinished(query, papers, QStringLiteral("arxiv"));
    });
}

void LiteratureFinder::lookupAsync(const QString &title)
{
    if (title.trimmed().isEmpty()) {
        emit lookupFinished(title, PaperInfo(), QStringLiteral("论文名称为空"));
        return;
    }
    if (m_busy) {
        emit lookupFinished(title, PaperInfo(), QStringLiteral("已有文献任务在跑"));
        return;
    }
    m_busy = true;
    startS2Match(title);
}

void LiteratureFinder::startS2Match(const QString &title)
{
    const int gen = ++m_generation;
    QUrl url(QStringLiteral("https://api.semanticscholar.org/graph/v1/paper/search/match"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("query"), title);
    q.addQueryItem(QStringLiteral("fields"), s2FieldsParam());
    url.setQuery(q);

    emit stateChanged(QStringLiteral("查找论文…（%1）").arg(title.left(40)));
    QNetworkRequest req(url);
    req.setTransferTimeout(kS2TimeoutMs);
    m_reply = nam()->get(req);
    connect(m_reply, &QNetworkReply::finished, this, [this, gen, title]() {
        if (gen != m_generation.load()) {
            m_reply = nullptr;
            return;
        }
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();

        // match 端点：404=未收录该标题（明确报因，不回退）；其它非 200=网络/限流问题
        // → arXiv 回退（缺引用数，材料端标注"预印本元数据"——S2 在部分网络不可达，
        //   不回退则对比功能在该环境全挂，探针实测）
        if (status == 404) {
            m_busy = false;
            emit lookupFinished(title, PaperInfo(),
                                QStringLiteral("Semantic Scholar 未收录该论文（可检查名称拼写）"));
            return;
        }
        if (status != 200) {
            Logger::instance().warn(
                QStringLiteral("S2 匹配失败(HTTP %1)：回退 arXiv").arg(status));
            startArxivLookup(title);
            return;
        }
        const QVector<PaperInfo> papers = LitParse::parseS2Response(body);
        if (papers.isEmpty()) {
            m_busy = false;
            emit lookupFinished(title, PaperInfo(), QStringLiteral("返回数据无法解析"));
            return;
        }
        m_busy = false;
        emit lookupFinished(title, papers.first(), QString());
    });
}

// 单篇匹配的 arXiv 回退：标题检索取首条（无被引数；材料端按 -1 口径呈现）
void LiteratureFinder::startArxivLookup(const QString &title)
{
    const int gen = ++m_generation;
    QUrl url(QStringLiteral("http://export.arxiv.org/api/query"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("search_query"), QStringLiteral("all:%1").arg(title));
    q.addQueryItem(QStringLiteral("max_results"), QStringLiteral("1"));
    url.setQuery(q);

    emit stateChanged(QStringLiteral("查找论文…（%1，arXiv 回退）").arg(title.left(30)));
    QNetworkRequest req(url);
    req.setTransferTimeout(kS2TimeoutMs);
    m_reply = nam()->get(req);
    connect(m_reply, &QNetworkReply::finished, this, [this, gen, title]() {
        if (gen != m_generation.load()) {
            m_reply = nullptr;
            return;
        }
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();

        m_busy = false;
        if (status != 200) {
            emit lookupFinished(title, PaperInfo(),
                                QStringLiteral("文献元数据获取失败（S2 HTTP 异常且 arXiv 回退也失败，"
                                               "请检查网络）"));
            return;
        }
        const QVector<PaperInfo> papers = LitParse::parseArxivAtom(body);
        if (papers.isEmpty()) {
            emit lookupFinished(title, PaperInfo(),
                                QStringLiteral("两个数据源都未找到该论文（可检查名称拼写）"));
            return;
        }
        emit lookupFinished(title, papers.first(), QString());
    });
}

// 引用下钻（W4 前半，2026-11-16）：两步串行——标题 S2 match 拿 paperId →
// /paper/{id}/references 拉参考文献。查找阶段复用 lookupAsync（SingleShotConnection
// 一次性接 lookupFinished），结果经 referencesFinished 一次性回。
void LiteratureFinder::referencesAsync(const QString &title)
{
    if (title.trimmed().isEmpty()) {
        emit referencesFinished(title, {}, QStringLiteral("论文名称为空"));
        return;
    }
    if (m_busy) {
        emit referencesFinished(title, {}, QStringLiteral("已有文献任务在跑"));
        return;
    }
    connect(this, &LiteratureFinder::lookupFinished, this,
            [this, title](const QString &, const PaperInfo &paper, const QString &reason) {
                disconnect(this, &LiteratureFinder::lookupFinished, this, nullptr);
                if (paper.externalId.isEmpty()) {
                    // 未收录（或 match 失败）：references 空表 + 原因如实回
                    m_busy = false;
                    emit referencesFinished(title, {},
                                            reason.isEmpty()
                                                ? QStringLiteral("未找到该论文的引用记录")
                                                : reason);
                    return;
                }
                startS2References(paper.externalId, title);
            },
            Qt::SingleShotConnection);
    lookupAsync(title);
}

void LiteratureFinder::startS2References(const QString &paperId, const QString &title)
{
    const int gen = ++m_generation;
    QUrl url(QStringLiteral("https://api.semanticscholar.org/graph/v1/paper/%1/references")
                 .arg(paperId));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("fields"),
                   QStringLiteral("title,year,externalIds,citationCount,openAccessPdf"));
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("100"));
    url.setQuery(q);

    emit stateChanged(QStringLiteral("拉取参考文献…（%1）").arg(title.left(40)));
    QNetworkRequest req(url);
    req.setTransferTimeout(kS2TimeoutMs);
    m_reply = nam()->get(req);
    connect(m_reply, &QNetworkReply::finished, this, [this, gen, title]() {
        if (gen != m_generation.load()) {
            m_reply = nullptr;
            return;
        }
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();
        m_busy = false;
        if (status != 200) {
            emit referencesFinished(title, {},
                                    QStringLiteral("S2 参考文献接口 HTTP %1").arg(status));
            return;
        }
        // {"data":[{"citedPaper":{title,year,…}}]}
        QJsonParseError perr;
        const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
        const QJsonArray data = doc.object().value(QStringLiteral("data")).toArray();
        QVector<PaperInfo> refs;
        for (const QJsonValue &v : data) {
            const QJsonObject cp = v.toObject().value(QStringLiteral("citedPaper")).toObject();
            if (cp.isEmpty())
                continue;
            PaperInfo p;
            p.title = cp.value(QStringLiteral("title")).toString().trimmed();
            p.year = cp.value(QStringLiteral("year")).toInt();
            p.citationCount = cp.value(QStringLiteral("citationCount")).toInt();
            p.externalId = cp.value(QStringLiteral("externalIds"))
                               .toObject()
                               .value(QStringLiteral("CorpusId"))
                               .toVariant()
                               .toString();
            const QJsonObject oa = cp.value(QStringLiteral("openAccessPdf")).toObject();
            p.pdfUrl = oa.value(QStringLiteral("url")).toString();
            p.source = QStringLiteral("s2");
            if (!p.title.isEmpty())
                refs.append(p);
        }
        emit referencesFinished(title, refs, QString());
    });
}

void LiteratureFinder::downloadPdfAsync(const PaperInfo &paper, const QString &papersDir)
{
    if (m_busy) {
        emit failed(QStringLiteral("已有下载任务在跑"));
        return;
    }
    if (paper.pdfUrl.isEmpty()) {
        emit failed(QStringLiteral("该文献没有开放获取的 PDF 链接，无法下载"));
        return;
    }
    const QString target = QDir(papersDir).filePath(QStringLiteral("%1_%2.pdf")
                                                        .arg(sanitizeFileName(paper.title),
                                                             paper.externalId.isEmpty()
                                                                 ? QStringLiteral("noid")
                                                                 : paper.externalId));
    // 已有同名文件（之前下过）：直接复用，不重复下载
    if (QFileInfo::exists(target)) {
        emit downloadFinished(target, paper.title);
        return;
    }
    m_downloadAttempt = 0;
    startDownload(paper, target);
}

// 下载核心（含中断自动重试一次——网络直链中途断流是常态，探针实测 61% 断）
void LiteratureFinder::startDownload(const PaperInfo &paper, const QString &target)
{
    m_busy = true;
    m_downloadPaper = paper;
    const int gen = ++m_generation;
    QDir(QFileInfo(target).absolutePath()).mkpath(QStringLiteral("."));
    emit stateChanged(m_downloadAttempt == 0
                          ? QStringLiteral("下载文献 PDF…")
                          : QStringLiteral("下载文献 PDF…（重试）"));
    QNetworkRequest req(QUrl(paper.pdfUrl));
    req.setTransferTimeout(kDownloadTimeoutMs);
    m_reply = nam()->get(req);

    m_saveFile = new QSaveFile(target);
    if (!m_saveFile->open(QIODevice::WriteOnly)) {
        delete m_saveFile;
        m_saveFile = nullptr;
        m_busy = false;
        emit failed(QStringLiteral("创建本地文件失败：%1").arg(target));
        return;
    }
    m_downloadTitle = paper.title;
    m_downloadBytes = 0;

    connect(m_reply, &QNetworkReply::downloadProgress, this, [this, gen](qint64 done, qint64 total) {
        if (gen != m_generation.load())
            return;
        if (total > 0)
            emit downloadProgress(int(done * 100 / total));
    });
    connect(m_reply, &QNetworkReply::readyRead, this, [this, gen]() {
        if (gen != m_generation.load() || !m_saveFile)
            return;
        m_saveFile->write(m_reply->readAll());
        m_downloadBytes = m_saveFile->size();
    });
    connect(m_reply, &QNetworkReply::finished, this, [this, gen, target]() {
        if (gen != m_generation.load()) {
            m_reply = nullptr;
            return;
        }
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString title = m_downloadTitle;
        reply->deleteLater();
        QSaveFile *f = m_saveFile;
        m_saveFile = nullptr;

        // 内容层校验：HTTP 200、体积合理、commit 成功。头 4 字节 %PDF 校验在 commit 后
        // 对成品文件做（部分站点对直链回 HTML 错误页——HTTP 200 也要过内容关）
        bool committed = false;
        bool pdfHead = false;
        qint64 written = 0;
        if (f) {
            written = f->size();
            committed = f->commit();
            if (!committed)
                Logger::instance().warn(QStringLiteral("文献 PDF 落盘失败：%1 — %2")
                                            .arg(target, f->errorString()));
        }
        if (committed) {
            QFile out(target);
            if (out.open(QIODevice::ReadOnly)) {
                pdfHead = out.read(4) == "%PDF";
            }
        }
        const bool ok = status == 200 && written > 1000 && committed && pdfHead;
        delete f;
        if (ok) {
            m_busy = false;
            m_downloadAttempt = 0;
            Logger::instance().info(QStringLiteral("文献 PDF 已下载：%1").arg(target));
            emit downloadFinished(target, title);
            return;
        }
        // 中断自动重试一次（QSaveFile 未 commit 已放弃半截临时文件，整个重下）
        if (m_downloadAttempt < 1) {
            ++m_downloadAttempt;
            m_busy = false;
            Logger::instance().warn(
                QStringLiteral("文献下载中断（HTTP %1），自动重试").arg(status));
            startDownload(m_downloadPaper, target);
            return;
        }
        m_busy = false;
        m_downloadAttempt = 0;
        emit failed(QStringLiteral("文献 PDF 下载失败（HTTP %1，内容非 PDF 或写入中断，已重试一次）")
                        .arg(status));
    });
}
