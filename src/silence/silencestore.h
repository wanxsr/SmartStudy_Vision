// ===== 静音段存储：SilenceRange 列表按视频路径缓存，silenceChanged(path) 信号驱动面板刷新。
#ifndef SILENCESTORE_H
#define SILENCESTORE_H

#include <QMap>
#include <QObject>
#include <QString>
#include <QVector>

// 一段静音区间（毫秒，含边界）
struct SilenceRange
{
    qint64 start = 0;
    qint64 end = 0;
    bool isValid() const { return end > start; }
    qint64 duration() const { return end - start; }
};

// 静音区间存储单例（按视频路径）
class SilenceStore : public QObject
{
    Q_OBJECT
public:
    static SilenceStore &instance();

    bool hasRanges(const QString &videoPath) const;
    QVector<SilenceRange> ranges(const QString &videoPath) const;
    void setRanges(const QString &videoPath, const QVector<SilenceRange> &ranges);
    void clearRanges(const QString &videoPath);

signals:
    void silenceChanged(const QString &videoPath);

private:
    explicit SilenceStore(QObject *parent = nullptr);
    QMap<QString, QVector<SilenceRange>> m_ranges;
};

#endif // SILENCESTORE_H
