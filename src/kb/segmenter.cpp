#include "segmenter.h"

#include <QHash>
#include <algorithm>

namespace SegmentFusion {

namespace {

constexpr qint64 kBoundaryMergeMs = 5000;  // 时间接近此值的边界合并为一个
constexpr qint64 kMinSegmentMs = 60000;    // 不足 1 分钟的段并入相邻段
constexpr qint64 kMaxSegmentMs = 300000;   // 超过 5 分钟的段按场景切换点再切
constexpr int kMaxSegments = 80;           // 分段总数上限（超出把最短段并入邻居，控请求量）

// 主边界优先级：数字越小优先级越高（时间接近合并时保留高优先级的边界）
int boundaryPriority(const Clip &c)
{
    switch (c.type) {
    case Clip::Manual:
        return 0; // 用户手动断点
    case Clip::Ai:
    case Clip::Keyword:
        return 1; // 智能断点（AI 识别 / 关键词触发）
    case Clip::Scene:
        // 段落空档切出的"段落断点"是真实的内容边界；实时"场景切换"只是镜头切换，
        // 密度高、语义弱，不作主边界（fuse 里单独收集，仅供超长段再切）
        return c.label == QStringLiteral("场景切换") ? -1 : 1;
    }
    return 1;
}

struct Boundary
{
    qint64 time = 0;
    int priority = 1;
};

// 时间接近的边界合并为一个：保留优先级最高者（同级取最早时间）
QVector<Boundary> mergeBoundaries(QVector<Boundary> in)
{
    std::sort(in.begin(), in.end(),
              [](const Boundary &a, const Boundary &b) { return a.time < b.time; });
    QVector<Boundary> out;
    for (const Boundary &b : in) {
        if (!out.isEmpty() && b.time - out.last().time < kBoundaryMergeMs) {
            if (b.priority < out.last().priority)
                out.last() = b; // 高优先级接管（时间也随之取高优先级者的位置）
            continue;
        }
        out << b;
    }
    return out;
}

// 把 [from, to) 的字幕归入段内
void fillCues(ContentSegment &seg, const QVector<Subtitle::Cue> &cues)
{
    for (const Subtitle::Cue &c : cues) {
        if (c.start >= seg.startMs && c.start < seg.endMs)
            seg.cues << c;
    }
}

// 段治理第一轮：不足 kMinSegmentMs 的段并入前一段（无前段则并后一段），直到全部达标
void mergeShortSegments(QVector<QPair<qint64, qint64>> &ranges)
{
    for (int i = 0; i < ranges.size();) {
        const qint64 len = ranges.at(i).second - ranges.at(i).first;
        if (len >= kMinSegmentMs || ranges.size() <= 1) {
            ++i;
            continue;
        }
        if (i > 0) {
            ranges[i - 1].second = ranges.at(i).second; // 并入前段
            ranges.removeAt(i);
        } else {
            ranges[0].second = qMax(ranges[0].second, ranges.at(1).second); // 并入后段
            ranges[0].first = qMin(ranges[0].first, ranges.at(1).first);
            ranges.removeAt(1);
            i = 0; // 首段长度已变，从头再查
        }
    }
}

} // namespace

QVector<ContentSegment> fuse(const QVector<Subtitle::Cue> &cues,
                             const QVector<Clip> &clips, qint64 durationMs)
{
    QVector<ContentSegment> out;
    if (cues.isEmpty())
        return out;

    // 收尾时间：媒体时长未知时用最后一条字幕的结束时间兜底
    qint64 tail = durationMs > 0 ? durationMs : 0;
    if (tail <= 0) {
        for (const Subtitle::Cue &c : cues)
            tail = qMax(tail, c.end);
        tail += 1000;
    }

    // 收集主边界与次级场景切换点
    QVector<Boundary> primary;
    QVector<qint64> scenePoints;
    for (const Clip &c : clips) {
        const int p = boundaryPriority(c);
        if (p < 0) {
            scenePoints << c.start;
            continue;
        }
        if (c.start > 0 && c.start < tail)
            primary << Boundary{c.start, p};
    }
    // 贪心切块按时间推进，场景点必须有序去重（纯函数不假设调用方传入有序 clips）
    std::sort(scenePoints.begin(), scenePoints.end());
    scenePoints.erase(std::unique(scenePoints.begin(), scenePoints.end()),
                      scenePoints.end());

    // 切段：首段从 0 开始，其余从各边界开始
    const QVector<Boundary> merged = mergeBoundaries(primary);
    QVector<QPair<qint64, qint64>> ranges;
    qint64 prev = 0;
    for (const Boundary &b : merged) {
        if (b.time > prev && prev < tail)
            ranges << qMakePair(prev, qMin(b.time, tail));
        prev = b.time;
    }
    if (prev < tail)
        ranges << qMakePair(prev, tail);
    if (ranges.isEmpty())
        ranges << qMakePair(qint64(0), tail);

    // 段长治理：短段并邻 → 长段按场景切换点再切
    mergeShortSegments(ranges);
    for (int i = 0; i < ranges.size(); ++i) {
        const qint64 len = ranges.at(i).second - ranges.at(i).first;
        if (len <= kMaxSegmentMs)
            continue;
        // 收集段内的场景切换点（距两端至少 5s），按"切完每段仍 ≥1 分钟"贪心切分
        QVector<qint64> cuts;
        qint64 lastCut = ranges.at(i).first;
        for (qint64 sp : scenePoints) {
            if (sp <= ranges.at(i).first + kBoundaryMergeMs
                || sp >= ranges.at(i).second - kBoundaryMergeMs)
                continue;
            if (sp - lastCut >= kMinSegmentMs
                && ranges.at(i).second - sp >= kMinSegmentMs) {
                cuts << sp;
                lastCut = sp;
            }
        }
        if (cuts.isEmpty())
            continue;
        QVector<QPair<qint64, qint64>> pieces;
        qint64 from = ranges.at(i).first;
        for (qint64 c : cuts) {
            pieces << qMakePair(from, c);
            from = c;
        }
        pieces << qMakePair(from, ranges.at(i).second);
        ranges.removeAt(i);
        for (int k = 0; k < pieces.size(); ++k)
            ranges.insert(i + k, pieces.at(k));
        i += pieces.size() - 1; // 跳过新插入的段继续检查
    }

    // 总数上限：反复把最短段并入前一段（无前段并后段），控住云端请求量
    while (ranges.size() > kMaxSegments) {
        int shortest = 0;
        for (int i = 1; i < ranges.size(); ++i) {
            const qint64 a = ranges.at(i).second - ranges.at(i).first;
            const qint64 b = ranges.at(shortest).second - ranges.at(shortest).first;
            if (a < b)
                shortest = i;
        }
        if (shortest > 0) {
            ranges[shortest - 1].second = ranges.at(shortest).second;
            ranges.removeAt(shortest);
        } else {
            ranges[0].second = ranges.at(1).second;
            ranges.removeAt(1);
        }
    }

    // 组装分段：字幕归段、收集段内断点标签与用户标注关键词
    for (const auto &r : ranges) {
        ContentSegment seg;
        seg.startMs = r.first;
        seg.endMs = r.second;
        fillCues(seg, cues);
        if (seg.cues.isEmpty())
            continue; // 纯间隙段（片头曲/静音）不产卡片
        for (const Clip &c : clips) {
            if (boundaryPriority(c) < 0)
                continue; // 实时"场景切换"语义弱：不作主边界，也不当"用户标注"喂给卡片提示词
            if (c.start >= seg.startMs && c.start < seg.endMs
                && !c.label.trimmed().isEmpty() && !seg.userLabels.contains(c.label.trimmed()))
                seg.userLabels << c.label.trimmed();
        }
        for (const Subtitle::Cue &c : seg.cues) {
            for (const QString &k : c.keywords) {
                const QString kw = k.trimmed();
                if (!kw.isEmpty() && !seg.keywords.contains(kw))
                    seg.keywords << kw;
            }
        }
        out << seg;
    }
    return out;
}

} // namespace SegmentFusion
