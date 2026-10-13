// GENERATED from src/llm/llmutils.cpp — do not edit
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>

namespace LlmUtils {
bool parseSseFrame(const QByteArray &frame, QString *delta, bool *done, QString *error)
{
    if (delta)
        delta->clear();
    if (done)
        *done = false;
    if (error)
        error->clear();

    bool sawData = false;
    const QList<QByteArray> lines = frame.split('\n');
    for (QByteArray line : lines) {
        line = line.trimmed(); // 顺带吃掉 CRLF 的 \r
        if (!line.startsWith(QByteArrayLiteral("data:")))
            continue; // 空行、: 开头的 keep-alive 注释、event: 行都跳过
        sawData = true;
        const QByteArray payload = line.mid(5).trimmed();
        if (payload.isEmpty())
            continue;
        if (payload == QByteArrayLiteral("[DONE]")) {
            if (done)
                *done = true;
            continue;
        }
        const QJsonObject obj = QJsonDocument::fromJson(payload).object();
        // 帧内错误：{"error":{"message":"…"}}
        const QString errMsg = obj.value(QStringLiteral("error"))
                                   .toObject()
                                   .value(QStringLiteral("message"))
                                   .toString();
        if (!errMsg.isEmpty()) {
            if (error)
                *error = errMsg;
            continue;
        }
        // 首个 delta 帧只有 role、末帧 content 为空串，都取不到内容 → 留空跳过
        const QString piece = obj.value(QStringLiteral("choices"))
                                  .toArray()
                                  .at(0)
                                  .toObject()
                                  .value(QStringLiteral("delta"))
                                  .toObject()
                                  .value(QStringLiteral("content"))
                                  .toString();
        if (delta)
            *delta += piece;
    }
    return sawData;
}

int drainSseFrames(const QByteArray &buf, int *pos,
                   const std::function<void(const QByteArray &)> &onFrame)
{
    if (!pos)
        return 0;
    int count = 0;
    int sep = -1;
    while ((sep = buf.indexOf(QByteArrayLiteral("\n\n"), *pos)) >= 0) {
        const QByteArray frame = buf.mid(*pos, sep - *pos);
        *pos = sep + 2;
        ++count;
        if (onFrame)
            onFrame(frame);
    }
    return count;
}
}
