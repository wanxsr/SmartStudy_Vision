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

    // 字幕完整性：整片识别完成=true；实时识别进行中/部分续接=false。
    // 随 cues 一起持久化——部分字幕也要落盘，下次打开从断点续接而不是重新识别。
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
};

#endif // SUBTITLESTORE_H
