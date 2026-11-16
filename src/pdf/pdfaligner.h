// ===== 时刻↔页码对齐匹配（纯函数，命名空间暴露供离线自测抽取）+ PDF 页检索打分共用件。
//        原理：断点帧的画面 OCR 文字（板书/幻灯片）与 PDF 各页文本做词面匹配——
//        讲义型视频的画面文字直接来自讲义，命中即说明"此刻在讲这一页"。
#ifndef PDFALIGNER_H
#define PDFALIGNER_H

#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include "pdfdocstore.h" // PdfAlignRange

namespace PdfAlign {

// ---- 切词（帧 OCR / 页文本 / 问句通用）：标点空白粗切 + 中文功能词二次切分，
// 保留 ≥2 字 CJK 词与 ≥2 字符 ASCII 词（小写化）。口径与 QaTerms::splitTerms 一致
//（qaagent.cpp 内那份不对外暴露，此处独立实现供 PDF 侧与自测共用；改动两处需同步）
QStringList splitMatchTerms(const QString &text);

// ---- 词命中计数（问答材料选用/对齐共用）：terms 在 text 中的命中词种数——
// ASCII 词走 \b 词边界正则（修 "cat" 误中 "concatenate" 这类子串误命中），
// CJK 词走大小写不敏感 contains
int termHitCount(const QString &text, const QStringList &terms);

// ---- 页词索引：预切每页词集合，匹配时查哈希（对齐打分避免每帧全文本扫描）
struct PageTermIndex
{
    QVector<QPair<int, QSet<QString>>> pages; // {页号, 该页词集}
};
PageTermIndex buildIndex(const QVector<QPair<int, QString>> &pages); // 入参 {页号, 页文本}

// 单帧 OCR 文本 × 页索引 → 最佳页号（命中词种数最高，并列取更早页）。
// 得分 < minScore 返回 0（无对齐——板书杂字/页眉页脚误配挡掉）
int matchPage(const QString &frameText, const PageTermIndex &index, int minScore = 2);

// ---- 时刻命中合并：按时间序的 (timeMs, page) → 连续同页（间隔 ≤ maxGapMs）合并成
// 区间；区间尾延 tailMs（该页最后命中后再延一点，翻页检测有粒度）。页=0 的命中忽略；
// 结果按时间有序、endMs 与下一段起点钳制不重叠
QVector<PdfAlignRange> mergeRanges(const QVector<QPair<qint64, int>> &hits,
                                   qint64 maxGapMs = 20000, qint64 tailMs = 8000);

} // namespace PdfAlign

#endif // PDFALIGNER_H
