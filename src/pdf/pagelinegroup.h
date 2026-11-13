// ===== 视觉行分组（纯几何，仅依赖 QtCore）：把页上的文字框按纵向重叠聚成「视觉行」，
//        给每个框返回视觉行序号。page_blocks.line_no 的语义 = 本函数的输出——
//        「bounds 框的视觉行序号」（y 从小到大，0 起），不是 text() 按 \n 切分的
//        行号（P0a-1 已证内容流顺序 ≠ 阅读顺序，两套序号在双栏页必然分歧）。
//        由 pdfparser.cpp（落库）与 tools/tests/pdf_align2_probe.cpp（验证）共享——
//        探针验证的就是落库路径要跑的真实函数，不存在两份实现漂移。
//        规则演进记录：①首版「yCenter 距差 > 0.5×页框高中位数」在表格页失效
//        （表注词框被拆行、表头与数据行并行——升部/降部抬高 yCenter、混排字号使
//        中位数带宽失真），改纵向重叠规则；②首版以 owner（行索引）回写 assign[]，
//        一行多框互相覆盖——改为按框下标直返，框→行归属由调用方平行数组自持。
#ifndef PAGELINEGROUP_H
#define PAGELINEGROUP_H

#include <QVector>
#include <QtGlobal>
#include <algorithm>

namespace PageLines {

// 一个待分组框的最小几何信息（页面点坐标，y 向下增大）。
struct BoxGeom
{
    qreal top = 0;    // 框上缘
    qreal bottom = 0; // 框下缘
    qreal x1 = 0;
    qreal x2 = 0;
    qreal h = 0; // 框高（= bottom - top；重叠比例的分母之一）
};

// 把 boxes 聚成视觉行。返回与 boxes 等长的数组：assign[i] = 第 i 个框的视觉行序号
// （0 起，y 升序）。行内不排 x（x 序不影响 line_no 语义，调用方按需自排）；
// 框 → 所属文本行的映射由调用方自持（本函数不感知行文本）。
//
// 规则（纵向重叠）：按 top 升序（同上缘按 x1）扫，维护当前行的纵向包络
// [rowTop,rowBottom]；新框与包络的纵向重叠 ≥ 0.4×min(包络高, 框高) → 归入当前行
// 并扩大包络，否则开新行。同基线混排（升部/降部字框、上标）重叠 ~100% 天然同行；
// 相邻两行文字纵向不重叠天然分行；不依赖页级中位数，混排字号页（表格/公式）稳健。
// rowCountOut/bandHeightOut 可空：行总数 / 重叠因子（诊断用）。
inline QVector<int> assignVisualRows(const QVector<BoxGeom> &boxes, int *rowCountOut = nullptr,
                                     qreal *bandHeightOut = nullptr)
{
    if (rowCountOut)
        *rowCountOut = 0;
    if (bandHeightOut)
        *bandHeightOut = 0;
    QVector<int> assign(boxes.size(), -1);
    if (boxes.isEmpty())
        return assign;
    constexpr qreal kOverlapRatio = 0.4;
    if (bandHeightOut)
        *bandHeightOut = kOverlapRatio;
    QVector<int> order(boxes.size());
    for (int i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&boxes](int a, int b) {
        if (boxes[a].top != boxes[b].top)
            return boxes[a].top < boxes[b].top;
        return boxes[a].x1 < boxes[b].x1;
    });
    int row = -1;
    qreal rowTop = 0, rowBottom = 0;
    for (int idx : order) {
        const BoxGeom &b = boxes[idx];
        bool join = false;
        if (row >= 0) {
            const qreal overlap = qMin(rowBottom, b.bottom) - qMax(rowTop, b.top);
            const qreal smallerH = qMin(qMax(rowBottom - rowTop, 0.5), qMax<qreal>(b.h, 0.5));
            join = overlap >= kOverlapRatio * smallerH;
        }
        if (!join) {
            ++row;
            rowTop = b.top;
            rowBottom = b.bottom;
        } else {
            rowTop = qMin(rowTop, b.top);
            rowBottom = qMax(rowBottom, b.bottom);
        }
        assign[idx] = row;
    }
    if (rowCountOut)
        *rowCountOut = row + 1;
    return assign;
}

} // namespace PageLines

#endif // PAGELINEGROUP_H
