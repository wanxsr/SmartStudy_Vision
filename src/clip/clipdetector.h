// ===== 断点检测算法：关键词/段落断点检索 + 纯 C++ 场景变化检测(HSV 直方图差分)。
#ifndef CLIPDETECTOR_H
#define CLIPDETECTOR_H

#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>

#include "clipstore.h"
#include "subtitletypes.h"

// 关键词断点：把"包含用户关键词的字幕句"转成断点；关键词为空时按段落间隔(空档>1.5s)
// 产生"场景/小节"断点。纯文本计算，离线即时。
QVector<Clip> detectKeywordClips(const QString &videoPath,
                                 const QVector<Subtitle::Cue> &cues,
                                 const QStringList &keywords);

// HSV 场景切换检测器：逐帧喂入小尺寸缩略图，返回相邻帧差异分(0~1)。
// 基于色相直方图比较；纯 C++/Qt 实现，不依赖 OpenCV。需按播放顺序依次调用 addFrame。
class SceneChangeDetector
{
public:
    explicit SceneChangeDetector(float threshold = 0.55f);
    ~SceneChangeDetector();

    // 喂入一帧（内部缩放为小图并统计 HSV），返回与上一帧的差异分。
    // 首次调用(无历史)返回 0 并建立基准。
    float addFrame(const QImage &frame);

    void reset();

private:
    void computeHistogram(const QImage &frame, float *out) const;

    float m_threshold = 0.55f;
    float m_hist[16];
    bool m_hasPrev = false;
};

#endif // CLIPDETECTOR_H
