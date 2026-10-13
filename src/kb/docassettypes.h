// ===== 知识文档资产类型（纯数据头，无 QObject——供组稿纯函数与离线自测共用）=====
//        keyframes = AI 挑选的关键画面（视觉模型从断点候选帧里选出的复习要点帧）；
//        quiz = 自测题（按字幕+卡片生成的问答，Obsidian callout 形态进文档）。
#ifndef DOCASSETTYPES_H
#define DOCASSETTYPES_H

#include <QString>
#include <QVector>

// 一张关键画面：ms=视频内时间戳；caption=AI 写的"这张画面为什么重要"；
// thumb=缩略图文件名（位于 FrameGrabber::thumbDirFor(video) 下，如 "keyframe_0.jpg"）
struct KeyframeItem
{
    qint64 ms = 0;
    QString caption;
    QString thumb;
};

// 一道自测题
struct QuizItem
{
    QString question;
    QString answer;
};

#endif // DOCASSETTYPES_H
