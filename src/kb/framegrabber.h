// ===== 断点抓帧工具：ffmpeg 定位到断点时刻截一帧、缩放、存 JPEG。
//        从 TaskManager 的匿名函数上移为共享工具——内容总结（720 宽喂视觉模型）与
//        知识卡片（320 宽缩略图）两处共用，仅参数不同。
//        重活（阻塞式 QProcess）：只应在 QtConcurrent 工作线程调用；
//        进程挂 ProcessRegistry，程序退出时统一补杀。
#ifndef FRAMEGRABBER_H
#define FRAMEGRABBER_H

#include "clipstore.h"

#include <QPair>
#include <QString>
#include <QVector>

namespace FrameGrabber {

// 从 clips（调用方先按 Clip::isFrameSource 筛过）抓帧：每断点取 start+0.5s 一帧。
// 断点多于 maxFrames 时按时间均匀取样（覆盖首尾）；dir 不存在会自动创建。
// 返回 {断点时间ms, jpg 路径}，失败的帧静默跳过。
QVector<QPair<qint64, QString>> grabFrames(const QString &ffmpeg, const QString &video,
                                           const QVector<Clip> &clips, int maxFrames, int width,
                                           const QString &dir);

// 知识卡片缩略图的持久化目录（AppData/thumbs/<视频md5前12位>）。
// 不放 %TEMP%——缩略图要长期作卡片配图，临时目录会被系统清理。
QString thumbDirFor(const QString &video);

// 抓取任意精确时刻的单帧（AI 助手对话嵌图/画面截取用；与 grabFrames 的"断点+0.5s"
// 口径不同，这里就是用户指定/回答引用的那一帧）。文件按秒命名（frame_<秒>.jpg），
// 同一秒重复抓取直接复用已存在文件。返回 jpg 绝对路径，失败返回空串。
QString grabAt(const QString &ffmpeg, const QString &video, qint64 ms, int width,
               const QString &dir);

} // namespace FrameGrabber

#endif // FRAMEGRABBER_H
