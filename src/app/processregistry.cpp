#include "processregistry.h"

#include <QMutex>
#include <QThread>
#include <QProcess>
#include <QVector>

namespace ProcessRegistry {

namespace {
QMutex g_mutex;
QVector<QProcess *> g_procs;
} // namespace

void add(QProcess *process)
{
    if (!process)
        return;
    QMutexLocker locker(&g_mutex);
    if (!g_procs.contains(process))
        g_procs.append(process);
    // 对象析构（栈上 QProcess 出作用域 / deleteLater）时自动摘除
    QObject::connect(process, &QObject::destroyed, process, [](QObject *obj) {
        QMutexLocker locker(&g_mutex);
        g_procs.removeAll(static_cast<QProcess *>(obj));
    });
}

void killAll()
{
    QMutexLocker locker(&g_mutex);
    const QThread *cur = QThread::currentThread();
    for (QProcess *p : g_procs) {
        // 工作线程栈上的进程（抓帧/切片等，add 发生在 worker 线程）**绝不跨线程触碰**：
        // 对正被 worker waitForFinished 的 QProcess 并发 kill 是已实测的崩溃形态
        // （2026-09-12 第十五轮，ntdll 0xc000000d）。它们都有 ≤20s 的等待超时自然
        // 退出；退出竞态下最多残留几秒系统级子进程，远比崩溃便宜。
        if (p->thread() != cur)
            continue;
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(800);
        }
    }
    g_procs.clear();
}

} // namespace ProcessRegistry
