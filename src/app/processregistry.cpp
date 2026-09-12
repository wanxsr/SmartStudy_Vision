#include "processregistry.h"

#include <QMutex>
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
    for (QProcess *p : g_procs) {
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(800);
        }
    }
    g_procs.clear();
}

} // namespace ProcessRegistry
