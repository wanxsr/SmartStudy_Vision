// ===== 文献出口：BibTeX / RIS 导出（P0b 收尾，2026-11-15）=====
//        数据源=已解析文献（pdf_docs 首页文本）。元数据诚实口径：标题取首页前两行
//        拼合（arXiv 惯例，多数可信）；作者/年份/venue 从首页文本正则尽力抽取，抽不到
//        的字段不写——绝不编造（宁缺勿滥，条目自带 note 指回 PDF 路径便于人工补全）。
//        纯函数层可自测。
#ifndef BIBEXPORTER_H
#define BIBEXPORTER_H

#include <QString>
#include <QStringList>

namespace BibExporter {

struct Meta
{
    QString key;    // bib key（作者年份词，如 jones2016）
    QString title;
    QString author;
    QString year;
    QString journal;
};

// 从首页文本猜元数据（尽力抽取；抽不到的字段为空串）
Meta guessMeta(const QString &firstPageText, const QString &pdfPath);

QString toBibtex(const QStringList &pdfPaths);   // 多篇 @misc 条目
QString toRis(const QStringList &pdfPaths);      // 多篇 TY - JOUR 条目

} // namespace BibExporter

#endif // BIBEXPORTER_H
