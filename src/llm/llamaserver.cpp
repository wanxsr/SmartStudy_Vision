#include "llamaserver.h"

#include "logger.h"
#include "llmutils.h"
#include "processregistry.h"
#include "settingsdialog.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSemaphore>
#include <QSettings>
#include <QTimer>

#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
// 空闲自动停：常驻的 1.5B（Q4 约占 1.2~1.5GB 内存）挂满 10 分钟没人用就放掉，
// 下次请求再拉起（与现在每次冷启动等价，只慢一次）。游戏党/小内存机器友好。
constexpr int kIdleStopMs = 10 * 60 * 1000;
constexpr int kBootTimeoutMs = 60 * 1000; // 启动总时限（模型加载 + 健康就绪）
} // namespace

LlamaServer::LlamaServer(QObject *parent)
    : QObject(parent)
{
    m_exe = LlmUtils::locateLlamaServer();
    m_model = LlmUtils::locateGguf(AppSettings::polishModelPath(),
                                   QStringList{QStringLiteral("1.5b")});
    m_port = QSettings().value(QStringLiteral("llm/serverPort"), m_port).toInt();
    if (m_port < 1024 || m_port > 65535)
        m_port = 18733;

    m_nam = new QNetworkAccessManager(this);

    m_healthTimer = new QTimer(this);
    m_healthTimer->setInterval(400);
    connect(m_healthTimer, &QTimer::timeout, this, &LlamaServer::healthCheck);

    m_idleTimer = new QTimer(this);
    m_idleTimer->setSingleShot(true);
    m_idleTimer->setInterval(kIdleStopMs);
    connect(m_idleTimer, &QTimer::timeout, this, [this] {
        Logger::instance().info(QStringLiteral(
            "本地 llama-server 空闲超时，已自动停止（下次本地 LLM 请求会再拉起）"));
        stop();
    });
}

LlamaServer &LlamaServer::instance()
{
    static LlamaServer s;
    return s;
}

bool LlamaServer::available() const
{
    return !m_exe.isEmpty() && QFileInfo::exists(m_exe) && !m_model.isEmpty()
           && QFileInfo::exists(m_model);
}

QString LlamaServer::endpoint() const
{
    return QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(m_port);
}

QString LlamaServer::modelId() const
{
    return QFileInfo(m_model).completeBaseName();
}

void LlamaServer::ensureStarted()
{
    if (!available()) {
        const QString reason = m_exe.isEmpty()
            ? QStringLiteral("未找到 llama-server.exe（tools/llama）")
            : QStringLiteral("未找到校对模型 GGUF（tools/llama）");
        Logger::instance().warn(QStringLiteral("本地 llama-server 不可用：%1").arg(reason));
        emit startFailed(reason);
        return;
    }
    if (m_ready || m_starting)
        return;
    if (m_proc) {
        // stop() 杀掉旧进程后其 finished 可能尚未投递：弃旧保新。旧对象的收尾回调
        // 按"捕获的 proc == m_proc"比对（见下），迟到的旧事件不会误伤新实例
        m_proc->deleteLater();
        m_proc = nullptr;
    }

    m_starting = true;
    m_stopping = false;
    m_bootElapsed.start();
    Logger::instance().info(QStringLiteral("正在启动本地 llama-server（模型 %1，端口 %2）…")
                                .arg(QFileInfo(m_model).fileName())
                                .arg(m_port));
    emit stateChanged(QStringLiteral("正在启动本地 llama-server…"));

    m_proc = new QProcess(this);
    ProcessRegistry::add(m_proc); // 退出时统一补杀，不留孤儿进程
    connect(m_proc, &QProcess::started, m_proc, [proc = m_proc] {
#ifdef Q_OS_WIN
        // 降优先级：绝不与播放解码抢 CPU
        const auto pid = proc->processId();
        if (pid != 0) {
            HANDLE h = ::OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
            if (h) {
                ::SetPriorityClass(h, BELOW_NORMAL_PRIORITY_CLASS);
                ::CloseHandle(h);
            }
        }
#else
        Q_UNUSED(proc);
#endif
    });
    // FailedToStart 不会发 finished，必须在此清理；其余错误由 finished 统一收尾。
    // 捕获发起回调的具体 proc 并与成员比对：stop→重启窗口里迟到的旧事件不得碰新实例。
    // receiver 必须是 this 而不是 m_proc：receiver=m_proc 时，析构期 ~QProcess 还会发
    // finished，处理器去摸可能已被 deleteChildren 先删掉的 m_healthTimer → UAF 崩溃
    //（receiver=this 则 ~QObject 先断连，析构期静默）；探针 gdb 实测教训 2026-10-13
    connect(m_proc, &QProcess::errorOccurred, this,
            [this, proc = m_proc](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart || proc != m_proc)
            return;
        m_proc->deleteLater();
        m_proc = nullptr;
        m_healthTimer->stop();
        if (m_starting && !m_stopping) {
            m_starting = false;
            const QString reason =
                QStringLiteral("进程启动失败（缺运行库/端口 %1 被占用？高级用户可在注册表 "
                               "HKEY_CURRENT_USER\\Software\\ZhiYing\\ZhiYing 添加字符串值 "
                               "llm/serverPort 换端口后重启）")
                    .arg(m_port);
            Logger::instance().warn(QStringLiteral("本地 llama-server：%1").arg(reason));
            emit startFailed(reason);
        }
    });
    connect(m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, proc = m_proc](int code, QProcess::ExitStatus) {
                if (proc != m_proc)
                    return; // 旧实例的迟到收尾：新实例已接管，状态一律不动
                m_proc->deleteLater();
                m_proc = nullptr;
                m_ready = false;
                m_healthTimer->stop();
                if (m_starting && !m_stopping) {
                    m_starting = false;
                    const QString reason = QStringLiteral(
                                               "进程提前退出（code=%1，端口 %2 可能被占用？）")
                                               .arg(code)
                                               .arg(m_port);
                    Logger::instance().warn(
                        QStringLiteral("本地 llama-server：%1").arg(reason));
                    emit startFailed(reason);
                }
                m_stopping = false;
            });

    m_proc->setProgram(m_exe);
    // --parallel 2：双槽并发（字幕优化双块并行用）；-c 是全部槽共享的总上下文，
    // 12288 → 每槽 6144（校对单块提示 ~1.5k + 输出 ~1k，余量充足）
    m_proc->setArguments({QStringLiteral("-m"), m_model,
                          QStringLiteral("--host"), QStringLiteral("127.0.0.1"),
                          QStringLiteral("--port"), QString::number(m_port),
                          QStringLiteral("-c"), QStringLiteral("12288"),
                          QStringLiteral("--parallel"), QStringLiteral("2")});
    m_proc->start();
    m_healthTimer->start();
}

void LlamaServer::healthCheck()
{
    if (m_ready || !m_proc) {
        m_healthTimer->stop();
        return;
    }
    // 启动总时限：超过 60s 仍未就绪 → 判定失败（内存不足加载慢/端口异常等）
    if (m_bootElapsed.elapsed() > kBootTimeoutMs) {
        Logger::instance().warn(QStringLiteral("本地 llama-server 启动超时（%1s），终止并回退")
                                    .arg(kBootTimeoutMs / 1000));
        stop();
        emit startFailed(QStringLiteral("启动超时（%1s）").arg(kBootTimeoutMs / 1000));
        return;
    }
    QNetworkRequest req{QUrl(QStringLiteral("http://127.0.0.1:%1/health").arg(m_port))};
    req.setTransferTimeout(2000);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        // m_stopping：stop() 杀进程后 m_proc 要等 finished 投递才清空——这个窗口里
        // 恰好回 200 不算就绪（否则放行 worker 向垂死服务发请求）
        if (m_stopping || m_ready || !m_proc)
            return;
        // 200=就绪；503=模型加载中（继续轮询）；连接失败=还没监听（继续轮询）
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
            m_ready = true;
            m_starting = false;
            m_healthTimer->stop();
            m_idleTimer->start(); // 首次就绪开始计空闲
            Logger::instance().info(QStringLiteral("本地 llama-server 已就绪（%1s，%2）")
                                        .arg(m_bootElapsed.elapsed() / 1000.0, 0, 'f', 1)
                                        .arg(QFileInfo(m_model).fileName()));
            emit stateChanged(QStringLiteral("本地 llama-server 已就绪"));
            emit ready();
        }
    });
}

bool LlamaServer::waitForReady(int timeoutMs)
{
    if (isReady())
        return true;
    if (!available())
        return false;
    // shared_ptr 保活：tryAcquire 超时返回后，已入队未投递的 release 事件仍可能执行——
    // 栈上 QSemaphore 被 [&] 捕获会构成 use-after-free
    auto sem = std::make_shared<QSemaphore>();
    auto c1 = connect(this, &LlamaServer::ready, this, [sem] { sem->release(); },
                      Qt::QueuedConnection);
    auto c2 = connect(this, &LlamaServer::startFailed, this,
                      [sem](const QString &) { sem->release(); }, Qt::QueuedConnection);
    // lambda 重载（ensureStarted 非 slot，不能按名 invokeMethod）
    QMetaObject::invokeMethod(
        this, [this] { ensureStarted(); }, Qt::QueuedConnection);
    if (isReady()) { // 连接信号后复查：可能刚好就绪（错过信号则要白等一个超时）
        disconnect(c1);
        disconnect(c2);
        return true;
    }
    const bool ok = sem->tryAcquire(1, timeoutMs);
    disconnect(c1);
    disconnect(c2);
    return ok && isReady();
}

void LlamaServer::touch()
{
    if (m_ready)
        m_idleTimer->start(); // 有请求 → 重置 10 分钟空闲倒计时
}

void LlamaServer::stop()
{
    m_stopping = true;
    m_starting = false;
    m_ready = false;
    m_healthTimer->stop();
    m_idleTimer->stop();
    if (m_proc) {
        m_proc->kill(); // finished 回调负责 deleteLater 与复位 m_stopping
    }
}
