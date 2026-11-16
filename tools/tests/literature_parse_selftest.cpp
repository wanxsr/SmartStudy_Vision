// 文献响应解析自测（非产品代码）：验证 S2 JSON / arXiv Atom 的真实解析实现。
// 覆盖：S2 search 数组与 match 单对象、缺字段容忍、空壳行丢弃、ArXiv id 优先；
// arXiv entry 的标题/作者/年/pdf直链/arxiv id 去版本号、多 entry、feed 头部跳过。
// 用法见 tools/literature_parse_selftest.sh
#include "literature_parse_inline.h"

#include <QString>
#include <QVector>

#include <cstdio>

static int g_fail = 0;

static void checkInt(const char *name, qint64 got, qint64 want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       got : %lld\n       want: %lld\n", got, want);
        ++g_fail;
    }
}

static void checkStr(const char *name, const QString &got, const QString &want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       got : %s\n       want: %s\n",
                    got.toUtf8().constData(), want.toUtf8().constData());
        ++g_fail;
    }
}

int main()
{
    // ---- S2 /paper/search（数组响应）----
    const QByteArray s2Search = R"({
        "total": 2,
        "data": [
            {"paperId": "abc123", "title": "Attention Is All You Need",
             "year": 2017, "venue": "NeurIPS", "citationCount": 90000,
             "influentialCitationCount": 4000,
             "abstract": "The dominant sequence models...",
             "authors": [{"name": "Ashish Vaswani"}, {"name": "Noam Shazeer"}],
             "externalIds": {"ArXiv": "1706.03762", "DOI": "10.5555/3295222"},
             "openAccessPdf": {"url": "https://arxiv.org/pdf/1706.03762"}},
            {"paperId": "def456", "title": "", "year": 2020}
        ]
    })";
    const auto s2 = LitParse::parseS2Response(s2Search);
    checkInt("S2 search：条数（空壳行丢弃）", s2.size(), 1);
    if (!s2.isEmpty()) {
        checkStr("S2：标题", s2[0].title, QStringLiteral("Attention Is All You Need"));
        checkInt("S2：年份", s2[0].year, 2017);
        checkInt("S2：被引数", s2[0].citationCount, 90000);
        checkInt("S2：高影响引用", s2[0].influentialCount, 4000);
        checkStr("S2：venue", s2[0].venue, QStringLiteral("NeurIPS"));
        checkInt("S2：作者数", s2[0].authors.size(), 2);
        checkStr("S2：作者[0]", s2[0].authors.at(0), QStringLiteral("Ashish Vaswani"));
        checkStr("S2：ArXiv id 优先为外部 id", s2[0].externalId, QStringLiteral("1706.03762"));
        checkStr("S2：PDF 直链", s2[0].pdfUrl, QStringLiteral("https://arxiv.org/pdf/1706.03762"));
        checkStr("S2：源标记", s2[0].source, QStringLiteral("s2"));
    }

    // ---- S2 /search/match（单对象响应）----
    const QByteArray s2Match = R"({
        "paperId": "zzz789", "title": "BERT: Pre-training of Deep Bidirectional Transformers",
        "year": 2019, "venue": "NAACL", "citationCount": 70000,
        "influentialCitationCount": 3000, "abstract": "We introduce...",
        "authors": [{"name": "Jacob Devlin"}],
        "externalIds": {"DOI": "10.18653/v1/N19-1423"},
        "openAccessPdf": {"url": "https://aclanthology.org/N19-1423.pdf"}
    })";
    const auto m = LitParse::parseS2Response(s2Match);
    checkInt("S2 match：单对象条数", m.size(), 1);
    if (!m.isEmpty()) {
        checkStr("S2 match：无 ArXiv 时保留 paperId", m[0].externalId, QStringLiteral("zzz789"));
        checkStr("S2 match：标题", m[0].title,
                 QStringLiteral("BERT: Pre-training of Deep Bidirectional Transformers"));
    }

    // ---- S2 解析失败容忍 ----
    checkInt("S2：坏 JSON 返回空", LitParse::parseS2Response(QByteArray("not json")).size(), 0);

    // ---- arXiv Atom ----
    const QByteArray atom = R"(<?xml version="1.0" encoding="UTF-8"?>
<feed xmlns="http://www.w3.org/2005/Atom">
  <title type="html">ArXiv Query</title>
  <id>http://arxiv.org/api/abc</id>
  <updated>2024-01-01T00:00:00-05:00</updated>
  <entry>
    <id>http://arxiv.org/abs/1706.03762v7</id>
    <updated>2023-10-02T17:59:59Z</updated>
    <published>2017-06-12T17:57:34Z</published>
    <title type="html">Attention Is All You Need</title>
    <summary>  The dominant sequence
      models are based on...  </summary>
    <author><name>Ashish Vaswani</name></author>
    <author><name>Noam Shazeer</name></author>
    <link href="http://arxiv.org/abs/1706.03762v7" rel="alternate" type="text/html"/>
    <link title="pdf" href="http://arxiv.org/pdf/1706.03762v7" rel="related" type="application/pdf"/>
    <category term="cs.CL" scheme="http://arxiv.org/schemas/atoms"/>
  </entry>
  <entry>
    <id>http://arxiv.org/abs/1810.04805v2</id>
    <published>2019-05-24T17:59:59Z</published>
    <title>BERT: Pre-training of Deep Bidirectional Transformers</title>
    <summary>We introduce a new language representation model.</summary>
    <author><name>Jacob Devlin</name></author>
    <link href="http://arxiv.org/pdf/1810.04805v2" rel="related" type="application/pdf"/>
  </entry>
</feed>
)";
    const auto ax = LitParse::parseArxivAtom(atom);
    checkInt("arXiv：entry 条数（feed 头部跳过）", ax.size(), 2);
    if (ax.size() == 2) {
        checkStr("arXiv：标题（simplified 压空白）", ax[0].title, QStringLiteral("Attention Is All You Need"));
        checkInt("arXiv：published 取年", ax[0].year, 2017);
        checkInt("arXiv：作者数", ax[0].authors.size(), 2);
        checkStr("arXiv：id 去版本号", ax[0].externalId, QStringLiteral("1706.03762"));
        checkStr("arXiv：PDF 直链", ax[0].pdfUrl, QStringLiteral("http://arxiv.org/pdf/1706.03762v7"));
        checkInt("arXiv：无引用数（-1 口径）", ax[0].citationCount, -1);
        checkStr("arXiv：摘要非空", ax[0].abstract.isEmpty() ? QStringLiteral("空") : QStringLiteral("有"),
                 QStringLiteral("有"));
        checkStr("arXiv：第二条 id", ax[1].externalId, QStringLiteral("1810.04805"));
    }

    // ---- arXiv 解析失败容忍 ----
    checkInt("arXiv：非 XML 返回空", LitParse::parseArxivAtom(QByteArray("<oops>")).size(), 0);

    std::printf("\n%s（失败 %d 项）\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
