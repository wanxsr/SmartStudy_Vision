// ===== 内容 Agent · 信号融合分段：把字幕与各路断点信号对齐到一条时间轴，
//        切成供云端 LLM 逐段生成知识卡片的"内容分段"（设计文档模块 1）。
//        纯函数、无 IO，便于离线单测（tools/segmenter_selftest.sh）。
//
//        边界来源与优先级（时间接近 <5s 的边界合并为一个，取优先级最高者）：
//          1. 用户手动断点（Clip::Manual）              —— 最高
//          2. 智能断点（Clip::Ai / Keyword / 段落空档）  —— 次之
//          3. 实时场景切换点（Clip::Scene，"场景切换"）  —— 只作次级边界：
//             不直接切分，仅用于把超过 5 分钟的长段再切开（镜头切换太密，全用会碎）。
//
//        段长治理：不足 1 分钟的段并入相邻段；超过 5 分钟的段按场景切换点再切。
//        有意简化：设计里的"自动关键词（分词+词频）"不做本地中文分词——段关键词由
//        LLM 输出 + 用户标注的 cue.keywords 承担（无现成分词依赖，模型切词更准）。
#ifndef SEGMENTER_H
#define SEGMENTER_H

#include "clipstore.h"
#include "subtitletypes.h"

#include <QStringList>
#include <QVector>

namespace SegmentFusion {

// 一个内容分段：知识卡片生成的基本单位
struct ContentSegment
{
    qint64 startMs = 0;
    qint64 endMs = 0;      // 恒 > startMs
    QVector<Subtitle::Cue> cues; // 段内字幕（时间升序）
    QStringList userLabels;      // 段内断点标签（手动/AI 优先展示；交给 LLM 当提示）
    QStringList keywords;        // 段内用户标注关键词（cue.keywords 去重）
};

// 融合入口。durationMs<=0 时以最后一条字幕结束时间+1s 收尾。
// 无字幕时返回空（没有可分段的内容）。
QVector<ContentSegment> fuse(const QVector<Subtitle::Cue> &cues,
                             const QVector<Clip> &clips, qint64 durationMs);

} // namespace SegmentFusion

#endif // SEGMENTER_H
