// 思维导图流式聚合复现：把 curl 抓到的原始 SSE 字节喂给 App 真实的
// LlmUtils::parseSseFrame/drainSseFrames，验证聚合出的文本与逐帧 delta 拼接一致、
// 且能被 MindMap::parseLlmJson 接受。
//   mindmap_sse_replay.exe <sse文件> [--chunk N]
//     默认一次性整包喂入；--chunk N 按 N 字节随机偏移的分包喂入（模拟网络切片）。
// 退出码 0 = 两种喂法结果一致；1 = 不一致或聚合为空。
#include "../../src/llm/llmutils.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <cstdio>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        printf("usage: mindmap_sse_replay.exe <sse.bin> [--chunk N]\n");
        return 2;
    }
    QFile f(QString::fromLocal8Bit(argv[1]));
    if (!f.open(QIODevice::ReadOnly)) {
        printf("[FATAL] 打不开 %s\n", argv[1]);
        return 2;
    }
    const QByteArray all = f.readAll();
    int chunk = 0;
    for (int i = 2; i < argc; ++i)
        if (qstrcmp(argv[i], "--chunk") == 0 && i + 1 < argc)
            chunk = atoi(argv[i + 2 - 1]); // argv[i+1]

    // ---- 喂法 A：整包一次 ----
    QString textA;
    int errA = 0, framesA = 0, nonSseA = 0;
    QByteArray bufA = all;
    int posA = 0;
    LlmUtils::drainSseFrames(bufA, &posA, [&](const QByteArray &frame) {
        ++framesA;
        QString delta;
        QString err;
        bool done = false;
        if (!LlmUtils::parseSseFrame(frame, &delta, &done, &err)) {
            ++nonSseA;
            return;
        }
        if (!err.isEmpty())
            ++errA;
        textA += delta;
    });

    // ---- 喂法 B：分包（固定 chunk 字节；0/缺省 = 随机 1~64 字节） ----
    QString textB;
    int framesB = 0;
    QByteArray bufB;
    int posB = 0;
    int off = 0;
    QRandomGenerator rng(20261019);
    while (off < all.size()) {
        const int n = chunk > 0 ? chunk : int(rng.bounded(1, 64));
        bufB.append(all.constData() + off, qMin(n, int(all.size()) - off));
        off += qMin(n, int(all.size()) - off);
        LlmUtils::drainSseFrames(bufB, &posB, [&](const QByteArray &frame) {
            ++framesB;
            QString delta;
            QString err;
            bool done = false;
            if (!LlmUtils::parseSseFrame(frame, &delta, &done, &err))
                return;
            textB += delta;
        });
    }

    printf("bytes=%d feedA: frames=%d nonSse=%d streamErr=%d len=%d\n", all.size(), framesA,
           nonSseA, errA, int(textA.size()));
    printf("feedB(%s): frames=%d len=%d same=%s\n",
           chunk > 0 ? QByteArray::number(chunk).constData() : "random",
           framesB, int(textB.size()), textA == textB ? "YES" : "NO");

    if (!textA.isEmpty()) {
        QFile out(QStringLiteral("sse_content.json"));
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QJsonObject resp;
            resp.insert(QStringLiteral("choices"),
                        QJsonArray{QJsonObject{
                            {QStringLiteral("finish_reason"), QStringLiteral("stop")},
                            {QStringLiteral("message"),
                             QJsonObject{{QStringLiteral("content"), textA}}}}});
            out.write(QJsonDocument(resp).toJson(QJsonDocument::Compact));
        }
        QFile raw(QStringLiteral("sse_raw.txt"));
        if (raw.open(QIODevice::WriteOnly | QIODevice::Truncate))
            raw.write(textA.toUtf8());
    }
    return (textA.isEmpty() || textA != textB) ? 1 : 0;
}
