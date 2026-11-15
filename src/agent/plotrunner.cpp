#include "plotrunner.h"

#include "devroot.h"
#include "logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>

namespace {

// 便携 Python 候选（同 FontLibrary/LlmUtils 定位风格）：exe 旁优先，开发根兜底
QString locatePortablePython()
{
    const QString rel = QStringLiteral("tools/python/python.exe");
    const QString appDir = QCoreApplication::applicationDirPath()
                           + QLatin1Char('/') + rel;
    if (QFileInfo::exists(appDir))
        return appDir;
    const QString dev = DevRoot::candidate(QStringLiteral("tools/python/python.exe"));
    if (!dev.isEmpty())
        return dev;
    return QString();
}

} // namespace

PlotRunner::PlotRunner(QObject *parent)
    : QObject(parent)
{
}

bool PlotRunner::available()
{
    return !locatePortablePython().isEmpty();
}

QString PlotRunner::unavailableHint()
{
    return QStringLiteral(
        "绘图执行环境未就位：便携 Python 缺失（tools/python/python.exe）。"
        "开发机运行 bash tools/setup_portable_python.sh 一次性搭建；"
        "分发环境请随包携带 tools/python/ 目录。");
}

QString PlotRunner::outputImageFor(const QString &scriptPath)
{
    const QFileInfo fi(scriptPath);
    const QString img = fi.absolutePath() + QStringLiteral("/plot_output.png");
    return QFileInfo::exists(img) ? img : QString();
}

QString PlotRunner::auditScript(const QString &script)
{
    // import 白名单：绘图必需集（matplotlib/numpy/math/os 路径部分/datetime 等）。
    // os 全量放进来就带了 system/remove——os.system 单独黑名单硬拒。
    static const QStringList kAllowed = {
        QStringLiteral("matplotlib"), QStringLiteral("mpl_toolkits"),
        QStringLiteral("numpy"),      QStringLiteral("math"),
        QStringLiteral("os"),         QStringLiteral("datetime"),
        QStringLiteral("statistics"), QStringLiteral("json"),
        QStringLiteral("re"),         QStringLiteral("itertools"),
        QStringLiteral("collections"), QStringLiteral("random"),
        QStringLiteral("string"),     QStringLiteral("time")
    };
    // 黑名单模式（含注释形态规避）：命中即拒
    static const QStringList kForbidden = {
        QStringLiteral("socket"),    QStringLiteral("urllib"),
        QStringLiteral("requests"),  QStringLiteral("http"),
        QStringLiteral("subprocess"), QStringLiteral("shutil"),
        QStringLiteral("ctypes"),    QStringLiteral("multiprocessing"),
        QStringLiteral("tkinter"),   QStringLiteral("pickle"),
        QStringLiteral("os.system"), QStringLiteral("os.popen"),
        QStringLiteral("os.remove"), QStringLiteral("os.unlink"),
        QStringLiteral("os.rename"), QStringLiteral("os.rmdir"),
        QStringLiteral("eval("),     QStringLiteral("exec("),
        QStringLiteral("__import__"), QStringLiteral("open(") // 读外部文件=投毒通道，写由 savefig 约定完成
    };
    QString violations;
    // import 扫描：行首 import/from
    static const QRegularExpression importRe(
        QStringLiteral("^\\s*(?:import|from)\\s+([A-Za-z_][A-Za-z0-9_]*)"),
        QRegularExpression::MultilineOption);
    auto it = importRe.globalMatch(script);
    while (it.hasNext()) {
        const QString mod = it.next().captured(1);
        if (!kAllowed.contains(mod))
            violations += QStringLiteral("import %1（不在白名单）\n").arg(mod);
    }
    for (const QString &bad : kForbidden) {
        if (script.contains(bad))
            violations += QStringLiteral("包含受限调用/模块：%1\n").arg(bad);
    }
    return violations;
}

QString PlotRunner::environmentString()
{
    static QString cached;
    if (!cached.isEmpty())
        return cached;
    if (!available())
        return QStringLiteral("便携 Python 未就位");
    QProcess p;
    p.start(locatePortablePython(),
            { QStringLiteral("-c"),
              QStringLiteral("import sys, matplotlib; print(sys.version.split()[0],"
                             " matplotlib.__version__)") });
    // 探测一次性（首次调用同步等待 5s，之后缓存常驻——执行前必须拿到版本串）
    if (!p.waitForFinished(5000)) {
        p.kill();
        return QStringLiteral("版本探测失败");
    }
    cached = QStringLiteral("Python %1 / matplotlib %2")
                 .arg(QString::fromUtf8(p.readAllStandardOutput()).trimmed());
    return cached;
}

void PlotRunner::stop()
{
    ++m_gen;
    if (m_proc && m_proc->state() == QProcess::Running)
        m_proc->kill(); // finished 信号经代次校验丢弃
}

void PlotRunner::runScriptAsync(const QString &scriptPath, int timeoutMs)
{
    const QString py = locatePortablePython();
    if (py.isEmpty()) {
        emit finished(scriptPath, false, unavailableHint());
        return;
    }
    if (!QFileInfo::exists(scriptPath)) {
        emit finished(scriptPath, false, QStringLiteral("脚本文档不存在：%1").arg(scriptPath));
        return;
    }

    m_scriptPath = scriptPath;
    const int gen = ++m_gen; // stop() 作废口径：代次对不上 → kill 后的 finished 静默丢弃
    m_proc = new QProcess(this);
    m_proc->setWorkingDirectory(QFileInfo(scriptPath).absolutePath());
    // UTF-8 输出（脚本内 print 的错误信息经 bytes 解码，避免 GBK 乱码）
    m_proc->setProcessChannelMode(QProcess::MergedChannels);

    const QPointer<PlotRunner> guard(this);
    connect(m_proc, &QProcess::finished, this,
            [this, guard, scriptPath, gen](int code, QProcess::ExitStatus) {
                const QString out = QString::fromUtf8(m_proc->readAllStandardOutput());
                m_proc->deleteLater();
                m_proc = nullptr;
                if (!guard || gen != m_gen)
                    return;
                const bool ok = code == 0 && !outputImageFor(scriptPath).isEmpty();
                if (ok) {
                    Logger::instance().info(
                        QStringLiteral("绘图脚本执行成功：%1").arg(QFileInfo(scriptPath).fileName()));
                    emit finished(scriptPath, true, QString());
                } else {
                    Logger::instance().warn(
                        QStringLiteral("绘图脚本执行失败（rc=%1）：%2")
                            .arg(code)
                            .arg(out.right(600)));
                    // 出错回执带脚本尾部输出（Traceback 定位），交给对话展示
                    emit finished(scriptPath, false,
                                  out.trimmed().isEmpty()
                                      ? QStringLiteral("退出码 %1，且未产出 plot_output.png").arg(code)
                                      : out.trimmed().right(1200));
                }
            });
    // 超时杀进程（免费模型生成的脚本偶有死循环/长训练体量——90s 封顶）
    QTimer::singleShot(timeoutMs, this, [this, guard, timeoutMs, gen]() {
        if (guard && gen == m_gen && m_proc && m_proc->state() == QProcess::Running) {
            Logger::instance().warn(QStringLiteral("绘图脚本超时（%1s），强制终止").arg(timeoutMs / 1000));
            m_proc->kill();
        }
    });
    // 启动失败走 errorOccurred 信号（异步）——waitForStarted(8s) 会同步阻塞 GUI 线程
    //（杀毒扫描/python.exe 启动慢时 UI 冻结，五轮检测 R3 抓到，2026-11-14）
    connect(m_proc, &QProcess::errorOccurred, this,
            [this, guard, scriptPath](QProcess::ProcessError err) {
                if (err != QProcess::FailedToStart || !guard)
                    return;
                const QString msg =
                    QStringLiteral("便携 Python 启动失败（%1）").arg(m_scriptPath.isEmpty()
                                                                      ? scriptPath
                                                                      : m_scriptPath);
                Logger::instance().warn(msg);
                m_proc->deleteLater();
                m_proc = nullptr;
                emit finished(scriptPath, false, msg);
            });
    m_proc->start(py, { scriptPath }, QProcess::ReadOnly);
}
