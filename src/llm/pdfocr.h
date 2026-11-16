// ===== 扫描页视觉 OCR：把渲染出的 PDF 页图交给在线视觉模型提取文字（扫描件/纯图页兜底）。
//        与 FrameOcr 同款「批量串行 + 代次守卫 + stop() 静默取消」，但输入是页号+页图——
//        独立成类，不动视频帧识别链路。端点/Key/模型走视觉独立配置（LlmUtils::postVisionChat
//        已内置：留空跟随主 API，DeepSeek 等纯文本主 API 时可单独指到视觉服务商）。
#ifndef PDFOCR_H
#define PDFOCR_H

#include <QObject>
#include <QPair>
#include <QString>
#include <QVector>
#include <atomic>

class QNetworkReply;

class PdfOcr : public QObject
{
    Q_OBJECT
public:
    explicit PdfOcr(QObject *parent = nullptr);
    ~PdfOcr() override;

    bool available() const; // 已配在线 API Key（主 Key 或独立视觉 Key）即就绪

    using Page = QPair<int, QString>; // {页号(1-based), 页图 jpg 绝对路径}

    // 异步识别一批页；结果经 finished 以 {页号, 识别文字} 返回（识别不出的页不出现）。
    void startAsync(const QString &pdfPath, const QVector<Page> &pages);
    void stop(); // 中止在跑请求并作废在途结果

signals:
    void stateChanged(const QString &info); // 识别扫描页… 第 i/N 批
    void finished(const QString &pdfPath, const QVector<QPair<int, QString>> &texts);
    void failed(const QString &pdfPath, const QString &reason);

private:
    void requestNext();
    void finishOk(const QVector<QPair<int, QString>> &texts);
    void finishFail(const QString &reason);

    QString m_path;
    bool m_busy = false;
    QVector<Page> m_pages;
    QVector<QPair<int, QString>> m_results;
    int m_batchIndex = 0;
    int m_batchCount = 0;
    std::atomic<int> m_generation{0};
    QNetworkReply *m_reply = nullptr;
};

#endif // PDFOCR_H
