// ===== 绘图脚本执行器（2026-11-14 赛题"代码与绘图脚本生成"通道）=====
//        执行底座 = 便携 Python（tools/python/，embeddable + 离线 matplotlib，
//        见 tools/setup_portable_python.sh；赛机断网可控、随包分发）。
//        职责只有"跑脚本、收回执"：定位解释器、QProcess 执行（超时杀）、
//        约定输出物（脚本同目录 plot_output.png）读回。LLM 生成脚本文本、
//        组提示词、展示结果都在 mainwindow 的 dispatchPaperPlot——本类不碰网络。
#ifndef PLOTRUNNER_H
#define PLOTRUNNER_H

#include <QObject>
#include <QString>
#include <QVector>

#include <functional>

class QProcess;

class PlotRunner : public QObject
{
    Q_OBJECT
public:
    explicit PlotRunner(QObject *parent = nullptr);

    // 便携 Python 是否就位（tools/python/python.exe：exe 旁 → 开发根，两处候选）
    static bool available();

    // ---- 执行沙箱（2026-11-15 风险1 补边界：云端生成的代码=可执行幻觉，必须钉住）----
    // 脚本静态审计：import 白名单（绘图必需集）+ 黑名单模式硬拒（网络/子进程/系统删除/
    // 动态执行）。返回违规说明；空串=通过。这是提示词约束之外的结构性防线——提示词
    // 可被投毒材料绕过，静态审计不可绕。
    static QString auditScript(const QString &script);
    // 执行环境版本串（Python/matplotlib/模型），入库随脚本记录——"可复现"才不空话
    static QString environmentString();
    // 可行动指引（不可用时给设置/搭建说明，照抄 AGENTS 风格）
    static QString unavailableHint();

    // 执行一份脚本。约定：脚本须把成图 savefig 到"脚本同目录 plot_output.png"
    // （提示词模板已约束；本类只执行 + 读回）。
    // finished 恰好发一次；success=false 时 errorNonEmpty = 合并的 stderr/stdout 尾部。
    void runScriptAsync(const QString &scriptPath, int timeoutMs = 90000);
    // 取消在跑脚本（2026-11-15 审计修：绘图不在任务队列，dispatchPaperPlot 重复派发时
    // 旧进程此前不被取消——最多两个 python 并发空跑到超时）。作废后 finished 不再发。
    void stop();

    // 最近一次执行的输出图路径（脚本同目录 plot_output.png；不存在则为空）
    static QString outputImageFor(const QString &scriptPath);

signals:
    void finished(const QString &scriptPath, bool success, const QString &errorOrEmpty);

private:
    QProcess *m_proc = nullptr;
    QString m_scriptPath;
    int m_gen = 0; // 代次：stop() 作废在跑执行（kill 后的 finished 经校验丢弃）
};

#endif // PLOTRUNNER_H
