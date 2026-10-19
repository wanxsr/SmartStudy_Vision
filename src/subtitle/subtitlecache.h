// ===== 字幕成稿存储：识别/校对/编辑完毕的字幕持久化，下次播放直接调用 =====
// 存储位置：与续播记录同一个数据库（HistoryStore/history.db 的 subtitle_text 表），
// 字幕文本与"最后播放位置"随同一个视频文件一起走。每个视频一行：
// cues 数组 JSON（start/end/text/keywords）+ 生成引擎 model + 视频文件 size/mtime。
// 视频重新生成/改动后 size 或 mtime 不符 → 旧字幕自动失效删除，避免对不上的字幕被调用。
#ifndef SUBTITLECACHE_H
#define SUBTITLECACHE_H

#include "subtitletypes.h"

#include <QString>

namespace SubtitleCache {

// 将视频当前内存字幕固化入库（cues 为空则清除该视频记录）。model 为空时写空串。
// recognized=识别完毕；complete=已保存/可直接调用（识别完毕即可）；
// polished=AI 校对已完整跑过一轮（手动触发，独立于 complete）。
// 部分进度也落盘供断点续识别。
bool write(const QString &videoPath, const QVector<Subtitle::Cue> &cues, const QString &model,
           bool complete = true, bool recognized = true, bool polished = true);

// 尝试装载：仅当记录存在且视频文件 size/mtime 未变时才返回 true；
// 命中则填充 outCues/outModel/outComplete/outRecognized/outPolished（均可为 nullptr）；
// 视频已变化则删除失效记录并返回 false。
bool tryLoad(const QString &videoPath, QVector<Subtitle::Cue> *outCues, QString *outModel,
             bool *outComplete = nullptr, bool *outRecognized = nullptr,
             bool *outPolished = nullptr);

// 删除某视频的字幕成稿（覆盖重生成/移除课程时调用）
bool remove(const QString &videoPath);

} // namespace SubtitleCache

#endif // SUBTITLECACHE_H
