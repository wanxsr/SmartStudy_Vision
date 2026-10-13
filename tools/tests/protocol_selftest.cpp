// 协议解析自测（离线，不碰注册表、不建监听）：zhiying:// 跳转链接的解析规则。
// 用法见 tools/protocol_selftest.sh
#include "protocollink.h"

#include <QCoreApplication>
#include <QString>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, bool cond, const QString &detail = QString())
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                detail.isEmpty() ? "" : "  ", detail.toUtf8().constData());
    if (!cond)
        ++g_fail;
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);

    QString video;
    qint64 t = -1;

    // T1 标准链接
    video.clear();
    check("T1 标准链接可解析",
          ProtocolLink::parseJumpUrl(QStringLiteral("zhiying://open?video=abc.mp4&t=75"),
                                     &video, &t)
              && video == QStringLiteral("abc.mp4") && t == 75,
          QStringLiteral("video=%1 t=%2").arg(video).arg(t));

    // T2 百分号编码的中文文件名
    video.clear();
    check("T2 编码中文文件名解码",
          ProtocolLink::parseJumpUrl(
              QStringLiteral("zhiying://open?video=%E7%9F%A5%E6%98%A0.mp4&t=12"), &video, &t)
              && video == QString::fromUtf8("知映.mp4") && t == 12,
          video);

    // T3 绝对路径（含盘符与正斜杠）
    video.clear();
    check("T3 带路径视频",
          ProtocolLink::parseJumpUrl(
              QStringLiteral("zhiying://open?video=D:/videos/lesson01.mp4&t=0"), &video, &t)
              && video == QStringLiteral("D:/videos/lesson01.mp4") && t == 0,
          video);

    // T4 缺 t 参数 → t=0（回跳到片头也算合法）
    video.clear();
    check("T4 缺 t 合法且为 0",
          ProtocolLink::parseJumpUrl(QStringLiteral("zhiying://open?video=a.mp4"), &video, &t)
              && video == QStringLiteral("a.mp4") && t == 0);

    // T5 非 zhiying 协议拒绝
    check("T5 http 协议拒绝",
          !ProtocolLink::parseJumpUrl(QStringLiteral("http://example.com/a.mp4"), &video, &t));

    // T6 缺 video 拒绝
    check("T6 缺 video 拒绝",
          !ProtocolLink::parseJumpUrl(QStringLiteral("zhiying://open?t=100"), &video, &t));

    std::printf("\n%d 项失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
