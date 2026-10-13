// ===== SSE 增量解析自测（离线，不联网）=====
// 校验 LlmUtils::parseSseFrame（单帧协议解析）与 drainSseFrames（分包切帧）。
// 函数体由 tools/tests/gen_sse_parser.sh 用 awk 从 src/llm/llmutils.cpp 原样抽出。
// 最要紧的是最后两组用例：网络分包会把一帧从任意字节处截断，
// 「逐字节喂」与「一次喂完」必须得到完全相同的正文。
#include "sse_parsers_inline.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdio>

using namespace LlmUtils;

static int g_pass = 0;
static int g_fail = 0;

static void check(bool ok, const char *name, const QString &detail = QString())
{
    if (ok) {
        ++g_pass;
        return;
    }
    ++g_fail;
    std::printf("FAIL  %s%s%s\n", name, detail.isEmpty() ? "" : "  — ", qPrintable(detail));
}

// 真实抓下来的 SSE 样本（智谱 glm-4-flash-250414，逐字增量）
static QByteArray sampleSse()
{
    return QByteArray(
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"质\"}}]}\n"
        "\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"心\"}}]}\n"
        "\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"是\"}}]}\n"
        "\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"[00:12]\"}}]}\n"
        "\n"
        "data: {\"choices\":[{\"index\":0,\"finish_reason\":\"stop\","
        "\"delta\":{\"role\":\"assistant\",\"content\":\"\"}}],"
        "\"usage\":{\"prompt_tokens\":25,\"completion_tokens\":4}}\n"
        "\n"
        "data: [DONE]\n"
        "\n");
}

// 把整包按切分喂进去，返回累积正文（模拟 readyRead 分包到达）
static QString feed(const QByteArray &blob, const QVector<int> &chunks)
{
    QString text;
    QByteArray acc;
    int pos = 0;
    const auto onFrame = [&text](const QByteArray &frame) {
        QString delta;
        QString err;
        bool done = false;
        if (!parseSseFrame(frame, &delta, &done, &err))
            return;
        if (!err.isEmpty())
            return;
        text += delta;
    };
    int off = 0;
    for (int n : chunks) {
        acc.append(blob.mid(off, n));
        off += n;
        drainSseFrames(acc, &pos, onFrame);
    }
    if (off < blob.size()) {
        acc.append(blob.mid(off));
        drainSseFrames(acc, &pos, onFrame);
    }
    // 末尾没有空行收尾的残帧（真实场景里 finished 时才处理）
    if (pos < acc.size())
        onFrame(acc.mid(pos));
    return text;
}

int main()
{
    // ---------- 1. parseSseFrame：单帧协议 ----------
    {
        QString d, e;
        bool done = false;
        const bool saw = parseSseFrame(
            QByteArrayLiteral(
                "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"质\"}}]}"),
            &d, &done, &e);
        check(saw, "普通帧识别为 SSE");
        check(d == QStringLiteral("质"), "普通帧取到 delta", d);
        check(!done && e.isEmpty(), "普通帧无 DONE 无错误");
    }
    {
        QString d, e;
        bool done = false;
        // 首帧只有 role、没有 content 字段
        parseSseFrame(
            QByteArrayLiteral(
                "data: {\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\"}}]}"),
            &d, &done, &e);
        check(d.isEmpty(), "无 content 字段的帧 delta 留空", d);
    }
    {
        QString d, e;
        bool done = false;
        // 末帧 content 为空串
        parseSseFrame(QByteArrayLiteral("data: {\"choices\":[{\"index\":0,"
                                        "\"finish_reason\":\"stop\","
                                        "\"delta\":{\"content\":\"\"}}]}"),
                      &d, &done, &e);
        check(d.isEmpty(), "content 为空串的末帧 delta 留空", d);
    }
    {
        QString d, e;
        bool done = false;
        const bool saw = parseSseFrame(QByteArrayLiteral("data: [DONE]"), &d, &done, &e);
        check(saw && done, "识别 [DONE] 终止帧");
        check(d.isEmpty(), "[DONE] 不产生正文");
    }
    {
        QString d, e;
        bool done = false;
        parseSseFrame(QByteArrayLiteral("data: {\"error\":{\"message\":\"余额不足\"}}"), &d,
                      &done, &e);
        check(e == QStringLiteral("余额不足"), "取到帧内错误信息", e);
    }
    {
        QString d, e;
        bool done = false;
        const bool saw = parseSseFrame(QByteArrayLiteral(": keep-alive"), &d, &done, &e);
        check(!saw, "注释帧不算 SSE");
    }
    {
        QString d, e;
        bool done = false;
        const bool saw = parseSseFrame(
            QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"回车\"}}]}\r"),
            &d, &done, &e);
        check(saw && d == QStringLiteral("回车"), "CRLF 行尾能正确剥离", d);
    }

    // ---------- 2. drainSseFrames：只吃完整帧，残段留给下次 ----------
    {
        const QByteArray tail = QByteArrayLiteral("data: 半截");
        QByteArray buf = QByteArrayLiteral("data: A\n\ndata: B\n\n") + tail;
        int pos = 0;
        QStringList seen;
        const int n = drainSseFrames(buf, &pos, [&seen](const QByteArray &f) {
            seen << QString::fromUtf8(f);
        });
        check(n == 2, "只切出完整的两帧", QString::number(n));
        check(seen.size() == 2 && seen.at(1) == QStringLiteral("data: B"), "按序切帧");
        // 注意按字节比：QString::size() 数的是 UTF-16 码元，中文会少算
        check(pos == buf.size() - tail.size(), "游标停在残段之前（残段未被消费）",
              QString::number(pos));
    }

    // ---------- 3. 分包截断：逐字节喂 == 一次喂完（最关键的一组）----------
    const QByteArray blob = sampleSse();
    const QString expected = QStringLiteral("质心是[00:12]");
    {
        const QString onePass = feed(blob, {blob.size()});
        check(onePass == expected, "整包一次喂入的正文", onePass);
    }
    {
        QVector<int> oneByte;
        for (int i = 0; i < blob.size(); ++i)
            oneByte << 1;
        const QString byteWise = feed(blob, oneByte);
        check(byteWise == expected, "逐字节喂入的正文（跨包截断）", byteWise);
    }
    {
        // 伪随机分包：固定种子，结果可复现
        quint32 seed = 20260915u;
        for (int round = 0; round < 200; ++round) {
            QVector<int> chunks;
            int left = blob.size();
            while (left > 0) {
                seed = seed * 1103515245u + 12345u;
                const int n = 1 + int((seed >> 16) % 7u);
                const int take = qMin(n, left);
                chunks << take;
                left -= take;
            }
            const QString got = feed(blob, chunks);
            if (got != expected) {
                check(false, "随机分包与整包结果一致",
                      QStringLiteral("第 %1 轮得到「%2」").arg(round).arg(got));
                break;
            }
            if (round == 199)
                check(true, "随机分包与整包结果一致（200 轮）");
        }
    }

    std::printf("\nPASS=%d  FAIL=%d\n", g_pass, g_fail);
    return g_fail > 0 ? 1 : 0;
}
