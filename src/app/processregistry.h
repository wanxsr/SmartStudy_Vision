// ===== 外部进程注册表：跟踪所有由本程序启动的 ffmpeg/whisper-cli/sherpa-onnx 进程。
//        用户在识别/导出过程中关闭程序时，QProcess 的子进程不会随父进程退出而终止，
//        会变成孤儿进程继续占用 CPU —— closeEvent 里调用 killAll() 统一补杀。
#ifndef PROCESSREGISTRY_H
#define PROCESSREGISTRY_H

class QProcess;

namespace ProcessRegistry {

// 注册进程；对象销毁时自动从注册表移除
void add(QProcess *process);
// 强制终止所有仍在运行的外部进程（程序退出前调用）
void killAll();

} // namespace ProcessRegistry

#endif // PROCESSREGISTRY_H
