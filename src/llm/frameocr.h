// ===== 断点帧画面文字识别（OCR）：把断点截帧交给在线视觉模型（默认免费 GLM-4V-Flash），
//        提取 PPT 标题/板书/公式等画面文字（设计文档模块 3）。
//        逐批（≤4 帧/请求，视觉模型单请求硬上限 5 帧）串行请求；
//        调用方负责缓存分拣（CardStore::ocrFor）与结果落缓存（setOcr）——
//        本类只管请求与解析。离线降级：请求失败发 failed，调用方跳过画面文字继续纯文字生成。
#ifndef FRAMEOCR_H
#define FRAMEOCR_H

#include <QObject>
#include <QPair>
#include <QSet>
#include <QString>
#include <QVector>
#include <atomic>

class QNetworkReply;

class FrameOcr : public QObject
{
    Q_OBJECT
public:
    explicit FrameOcr(QObject *parent = nullptr);
    ~FrameOcr() override;

    bool available() const; // 已配在线 API Key 即就绪

    using Frame = QPair<qint64, QString>; // {断点时间ms, jpg 路径}

    // 异步识别一批帧；结果经 finished 以 {时间ms, 识别文字} 返回（失败的帧不出现）。
    void startAsync(const QString &videoPath, const QVector<Frame> &frames);
    void stop(); // 中止在跑请求并作废在途结果

signals:
    void finished(const QString &videoPath, const QVector<QPair<qint64, QString>> &texts);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info); // 识别画面文字… 第 i/N 批

private:
    void requestNext();
    void finish(const QVector<QPair<qint64, QString>> &texts);
    void finishFail(const QString &reason);

    QString m_path;
    QVector<Frame> m_frames;  // 本轮全部帧（时间升序）
    int m_batchIndex = 0;     // 下一批下标
    int m_batchCount = 0;     // 总批数
    QVector<QPair<qint64, QString>> m_results; // 已识别文本（按帧累积）
    bool m_busy = false;
    std::atomic<int> m_generation{0};
    QNetworkReply *m_reply = nullptr; // 在跑请求（供 stop 中止；对象由 LlmUtils 释放）
};

#endif // FRAMEOCR_H
