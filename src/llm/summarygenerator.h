// ===== 智能总结生成器：把视频字幕转录交给 LLM 生成结构化中文笔记。
//        双后端：①在线 OpenAI 兼容 API（默认，默认指向免费大模型 GLM-4-Flash，
//        用户可在设置里填任意兼容服务与 Key）；②本地 llama.cpp（离线兜底）。
//        短转录一次调用；长转录走 map-reduce（分块提取要点 → 逐组合并 → 结构化终稿），
//        全程异步；在线请求失败且本地模型就绪时自动回退本地；stop() 可终止/作废。
#ifndef SUMMARYGENERATOR_H
#define SUMMARYGENERATOR_H

#include "subtitletypes.h"

#include <QObject>
#include <QPair>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;
class QProcess;

class SummaryGenerator : public QObject
{
    Q_OBJECT
public:
    explicit SummaryGenerator(QObject *parent = nullptr);
    ~SummaryGenerator() override;

    // 在线（已配 Key）或本地（llama-cli + GGUF 齐备）任一就绪即可用
    bool available() const;
    // 生成该视频字幕的结构化总结（异步，结果经 finished 信号返回）。
    // frames 非空 → 图文总结模式：断点画面帧 + 字幕一起交给在线视觉模型（如 glm-4v-flash）。
    void generateAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                       const QVector<QPair<qint64, QString>> &frames = {});
    // 终止在跑的请求/进程并作废在途结果
    void stop();

signals:
    void finished(const QString &videoPath, const QString &markdown); // 总结文本（纯文本）
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info); // 进度描述（分块/合并中…）

private:
    void runMap(const QString &path, const QVector<Subtitle::Cue> &cues,
                const QStringList &chunkPrompts);
    void runMapNext(int gen, const QString &path);
    void collapseList(int gen, const QString &path); // 把 map 结果合并到 ≤maxBatch 再终稿
    void runFinal(int gen, const QString &path, const QStringList &bulletItems);
    void finish(int gen, const QString &path, const QStringList &items);
    void finishFail(int gen, const QString &path, const QString &reason);

    // 单次调用（自动按 m_useOnline 路由在线/本地）；成功回调 out，失败回调 reason。
    // 在线失败且本地就绪时自动切本地重跑同一提示词。
    void runPrompt(int gen, const QString &path, const QString &prompt, int maxNewTokens,
                   const std::function<void(const QString &out)> &ok,
                   const std::function<void(const QString &reason)> &fail);
    // 在线后端：OpenAI 兼容 chat/completions 一次请求
    void runOnlinePrompt(int gen, const QString &prompt, int maxNewTokens,
                         const std::function<void(const QString &out)> &ok,
                         const std::function<void(const QString &reason)> &fail);
    // 本地后端：llama-cli 单轮调用
    void runLocalPrompt(int gen, const QString &prompt, int maxNewTokens,
                        const std::function<void(const QString &out)> &ok,
                        const std::function<void(const QString &reason)> &fail);

    bool m_useOnline = false; // 本次生成会话的后端（generateAsync 时按设置解析）
    QString m_cli;
    QString m_model;
    bool m_busy = false;
    std::atomic<int> m_generation{0};
    std::shared_ptr<QProcess> m_proc;        // 本地在跑进程（供 stop 杀掉）
    QNetworkReply *m_reply = nullptr;        // 在线在跑请求（供 stop 中止；finished 后 deleteLater）
    QNetworkAccessManager *m_nam = nullptr;  // 懒建（须在 GUI 线程使用）

    QStringList m_chunkQueue; // map 待跑提示词
    QStringList m_mapOut;     // map 阶段结果（要点列表）
    QVector<QPair<qint64, QString>> m_pendingFrames; // 本次生成的断点画面（视觉模式，{时间ms, jpg路径}）
};

#endif // SUMMARYGENERATOR_H
