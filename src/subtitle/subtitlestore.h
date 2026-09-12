// ===== 字幕数据存储：按视频绝对路径缓存 Cue 列表，subtitleChanged(path) 信号驱动 UI 刷新。
#ifndef SUBTITLESTORE_H
#define SUBTITLESTORE_H

#include "subtitletypes.h"

#include <QMap>
#include <QObject>
#include <QString>

// 字幕库：按视频路径保存/读取该视频的字幕（会话内）。
class SubtitleStore : public QObject
{
    Q_OBJECT
public:
    static SubtitleStore &instance();

    void setCues(const QString &videoPath, const QVector<Subtitle::Cue> &cues);
    QVector<Subtitle::Cue> cues(const QString &videoPath) const;
    bool hasCues(const QString &videoPath) const;
    void removeCues(const QString &videoPath);

    // 两级状态：
    //   recognized = 识别完毕（整片覆盖完成，时间轴/文本已定）
    //   complete   = 已保存 = 识别完毕 **且** 优化（AI 校对）完毕。
    // 只有 complete 的字幕才视为成稿——重开视频不再做任何识别与优化；
    // recognized 而未 complete 的（优化被取消/中途关程序）只补跑优化，不重复识别。
    void setRecognized(const QString &videoPath, bool recognized);
    bool isRecognized(const QString &videoPath) const;
    void setComplete(const QString &videoPath, bool complete);
    bool isComplete(const QString &videoPath) const;

    bool loadFromSrt(const QString &videoPath, const QString &srtPath);
    bool saveToSrt(const QString &videoPath, const QString &srtPath) const;

    // 字幕来源模型标识（随字幕内存生命周期）：sensevoice / whisper / mock。
    // 为空=未知（如旧数据/未标记）。再次生成字幕时据此做“模型一致”比较。
    void setSubtitleModel(const QString &videoPath, const QString &model);
    QString subtitleModel(const QString &videoPath) const;

signals:
    void cuesChanged(const QString &videoPath);

private:
    SubtitleStore() = default;
    QMap<QString, QVector<Subtitle::Cue>> m_store;
    QMap<QString, QString> m_model;
    QMap<QString, bool> m_complete;
    QMap<QString, bool> m_recognized;
};

#endif // SUBTITLESTORE_H
