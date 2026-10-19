// ===== 关键画面挑选（视觉模型 GLM-4V-Flash）：从断点候选帧里选出对复习最有价值的几张。
//        输入 = FrameGrabber 抓好的候选帧（路径 + 时间戳），输出 = 选中帧的
//        {候选下标, 一句话说明}。挑选而非生成——画什么由视频决定，AI 只判断哪张值得看。
//        视觉模型单请求最多 5 图（服务端硬限）：候选多于 5 张时按时间顺序分批串行
//        挑选（全局编号、配额均摊、单批失败跳过），合并后最多 5 张。
//        纯解析函数（KeyframeParse::parsePickResponse）供离线自测抽取。
//        落盘持久化（拷 thumbDirFor + 写 DocAssetStore）由 TaskManager 收尾，本类只管挑。
#ifndef KEYFRAMEPICKER_H
#define KEYFRAMEPICKER_H

#include "generationguard.h"

#include <QObject>
#include <QPair>
#include <QString>
#include <QVector>

class QNetworkReply;

// 一次挑选结果：候选帧在输入列表中的下标 + 该画面"为什么重要"的一句话
struct KeyframePick
{
    int candidateIndex = -1;
    QString reason;
};

// 解析纯函数（命名空间暴露，供 tools 自测抽取真实实现）：
// 容忍 ```json 围栏与前后杂文；下标越界/重复条目剔除；最多保留 maxCount 张。
namespace KeyframeParse {
QVector<KeyframePick> parsePickResponse(const QString &text, int candidateCount, int maxCount);
}

class KeyframePicker : public QObject
{
    Q_OBJECT
public:
    explicit KeyframePicker(QObject *parent = nullptr);
    ~KeyframePicker() override;

    bool available() const; // 已配在线 API Key 即就绪（视觉模型走云端）

    // 挑选：candidates = 候选帧（时间戳毫秒, jpg 绝对路径）。结果经 finished 返回。
    void pickAsync(const QString &videoPath,
                   const QVector<QPair<qint64, QString>> &candidates);

    void stop(); // 中止在跑请求并作废在途结果

signals:
    void finished(const QString &videoPath, const QVector<KeyframePick> &picks);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info);

private:
    void runNextBatch(int gen);

    bool m_busy = false;
    GenerationGuard m_generation;
    QNetworkReply *m_reply = nullptr;
    // 分批状态（视觉模型单请求最多 5 图，候选多于 5 张时按时间顺序分批串行挑选）
    QString m_videoPath;
    QVector<QPair<qint64, QString>> m_candidates; // 全局有序；提示词/解析均用全局候选下标
    QVector<KeyframePick> m_picked;               // 各批挑选结果合并（批间下标天然不重叠）
    int m_totalCandidates = 0;
    int m_batchIndex = 0;
};

#endif // KEYFRAMEPICKER_H
