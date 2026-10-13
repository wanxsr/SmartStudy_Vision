// ===== zhiying:// 协议跳转：让 Obsidian 卡片里的时间戳链接能唤起本程序并跳到对应画面。
//        三件事：
//          1. registerProtocol：把协议注册进 HKCU\Software\Classes（无需管理员，
//             指向当前 exe；启动时幂等执行，exe 换位置后下次启动自动修正）。
//          2. 带协议链接启动的第二实例：把链接经 QLocalSocket 转发给已运行的主实例
//             后退出（只对协议启动做转发，普通双击启动不引入单实例限制，行为不变）。
//          3. 主实例 startServer：QLocalServer 收转发的链接，回调给主窗口处理。
//        链接格式：zhiying://open?video=<文件名或绝对路径>&t=<秒>
#ifndef PROTOCOLLINK_H
#define PROTOCOLLINK_H

#include <QString>
#include <functional>

namespace ProtocolLink {

// 解析跳转链接；非本协议或缺少 video 参数返回 false
bool parseJumpUrl(const QString &url, QString *video, qint64 *tSec);

// 协议唤起的第二实例：把链接转发给已运行的主实例；成功返回 true（调用方应立即退出）
bool forwardToRunningInstance(const QString &url);

// 主实例开始监听转发（幂等；收到链接后回调，回调在主线程执行）
void startServer(const std::function<void(const QString &url)> &onJumpUrl);

// 把协议注册进 HKCU（幂等；失败仅记日志，不影响启动）。main.cpp 在设置完
// 组织/应用名后调用。
void registerProtocol();

} // namespace ProtocolLink

#endif // PROTOCOLLINK_H
