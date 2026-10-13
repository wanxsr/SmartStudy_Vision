// ===== 常驻本地 llama-server（llama.cpp 自带的 OpenAI 兼容 HTTP 服务）=====
//        与"每块冷启动一次 llama-cli"相比：模型只加载一次，字幕校对等本地 LLM 任务
//        逐块省 ~10s；请求经 LlmUtils::postChat 指向 127.0.0.1 端点（endpoint 参数），
//        与云端共用同一套请求构造/错误解析/SSE 代码。
//        生命周期：首次本地 LLM 请求懒启动 → 空闲 10 分钟自动停（游戏/内存友好）→
//        下次请求再拉起。启动失败（端口占用/exe 缺失）由调用方回退 llama-cli 进程路径。
//        全程 GUI 线程操作（QProcess/QTimer/QNetworkAccessManager 同线程约束）。
#ifndef LLAMASERVER_H
#define LLAMASERVER_H

#include <QElapsedTimer>
#include <QObject>
#include <QString>

class QProcess;
class QTimer;
class QNetworkAccessManager;

class LlamaServer : public QObject
{
    Q_OBJECT
public:
    static LlamaServer &instance();

    // 具备启动条件（llama-server.exe 与 GGUF 模型都已找到）
    bool available() const;
    bool isReady() const { return m_ready; }     // 健康检查通过、可接请求
    bool isStarting() const { return m_starting; }
    // OpenAI 兼容端点：http://127.0.0.1:<port>/v1/chat/completions
    QString endpoint() const;
    // 请求体 model 字段（llama-server 按 GGUF 文件名主干注册模型）
    QString modelId() const;

    // GUI 线程调用：懒启动（异步，加载 1.5B 约 10s）。结果经 ready()/startFailed()；
    // 重复调用幂等（已在跑/已在启动则忽略）。
    void ensureStarted();
    // 任意线程调用：worker 线程等服务就绪（内部转发 GUI 线程 ensureStarted 并等信号）。
    // 超时/不可用返回 false，调用方回退 llama-cli 进程路径。
    bool waitForReady(int timeoutMs);
    // GUI 线程调用：有请求进来时摸一下空闲计时（重置 10 分钟倒计时）
    void touch();
    // 停止服务（空闲超时/程序退出时调用；下次请求会再拉起）
    void stop();

signals:
    void stateChanged(const QString &info); // 启动/就绪/停止/失败（日志用）
    void ready();
    void startFailed(const QString &reason);

private:
    explicit LlamaServer(QObject *parent = nullptr);
    void healthCheck(); // 轮询 /health：200=就绪，503=加载中继续等

    QString m_exe, m_model;
    int m_port = 18733;
    QProcess *m_proc = nullptr;
    QTimer *m_healthTimer = nullptr;
    QTimer *m_idleTimer = nullptr;
    QNetworkAccessManager *m_nam = nullptr;
    QElapsedTimer m_bootElapsed; // 启动总时限（60s 内必须就绪）
    bool m_ready = false;
    bool m_starting = false;
    bool m_stopping = false; // 主动 stop 不算 startFailed
};

#endif // LLAMASERVER_H
