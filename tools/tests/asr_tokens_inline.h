// GENERATED from src/subtitle/sensevoiceengine.cpp — do not edit
#include <QString>
#include <QVector>

#include "../../src/subtitle/subtitletypes.h"

struct TokenItem
{
    QString text;
    double startSec = 0;
};

// 模型事件标签是否为"背景音乐"。SenseVoice 对整段音频打一个事件标签（实测在本版导出里
// 位于 JSON 顶层 event 字段，非 token 流内联）：event=<|BGM|> 即模型自己听出这是配乐，
// 该窗任何文本都是幻觉，整体丢弃——语义级判定，比 silencedetect 音量门限可靠。
// 注意 <|Sing|>(唱歌)不算：歌词转写是内容本质（音乐视频短字幕条为已确认的正确行为）。
bool isBgmEventTag(const QString &eventTag)
{
    return eventTag == QStringLiteral("<|BGM|>");
}

QVector<Subtitle::Cue> tokensToCues(const QVector<TokenItem> &tokens, qint64 startMs,
                                    qint64 windowMs)
{
    QVector<Subtitle::Cue> cues;
    if (tokens.isEmpty())
        return cues;
    Subtitle::Cue cur;
    int charCount = 0;
    double lastStart = -10;
    auto flush = [&](double nextStartSec) {
        if (cur.text.isEmpty())
            return;
        // 条目结束 = 末 token 之后留读秒（可读性保留），长句按字数多留一拍
        // （28 字 ≈ 1.9s）；下一句紧随则无缝衔接。关键：绝不能跨过大段静音把
        // 结束时间拖到下一个 token——否则歌声停顿时一条 1~2 字的字幕会挂在
        // 画面上十几秒
        double endSec = lastStart + 0.8 + 0.04 * charCount;
        if (nextStartSec > 0)
            endSec = qMin(endSec, nextStartSec);
        qint64 endMs = startMs + qint64(endSec * 1000);
        if (windowMs > 0)
            endMs = qMin(endMs, startMs + windowMs);
        cur.end = qMax(cur.end, endMs);
        cues << cur;
        cur = Subtitle::Cue{}; // 必须重置，否则后续条目会累积前文
        charCount = 0;
    };
    for (const TokenItem &t : tokens) {
        const double gap = t.startSec - lastStart;
        // 断句优先级：明显停顿(0.8s) > 满18字后的中停顿(0.4s) > 28字硬上限。
        // 阈值偏宽松——字幕一行更长、节奏更完整，避免碎句
        if (!cur.text.isEmpty()
            && (gap > 0.8 || (charCount >= 18 && gap > 0.4) || charCount >= 28))
            flush(t.startSec);
        if (cur.text.isEmpty()) {
            cur.start = startMs + qint64(t.startSec * 1000);
            cur.end = cur.start;
        }
        cur.text += t.text;
        charCount += t.text.size();
        cur.end = startMs + qint64((t.startSec + 0.3) * 1000); // 单 token 时长估计
        lastStart = t.startSec;
        // 无停顿的连续语流：单条超 10s 强制断句
        if (cur.end - cur.start > 10000)
            flush(t.startSec + 0.3);
    }
    flush(-1);
    // 2 字碎条并回前条（如“x一”“y一”因说话停顿单独成条，观感差）；前条以“开放
    // 字”收尾（等/在/和/把…，几乎不会是句子收尾）也并回——两者都要求合并后可见
    // 字数 ≤24，结束时间取较大者（字幕跨停顿多挂一会可接受）
    QVector<Subtitle::Cue> mergedOut;
    mergedOut.reserve(cues.size());
    const auto visLen = [](const QString &s) {
        int n = 0;
        for (const QChar c : s)
            if (!c.isSpace())
                ++n;
        return n;
    };
    for (const Subtitle::Cue &c : cues) {
        if (!mergedOut.isEmpty()
            && (visLen(c.text) <= 2 || Subtitle::endsWithOpenClassChar(mergedOut.last().text))
            && visLen(mergedOut.last().text) + visLen(c.text) <= 24) {
            mergedOut.last().text += c.text;
            mergedOut.last().end = qMax(mergedOut.last().end, c.end);
            continue;
        }
        mergedOut << c;
    }
    return mergedOut;
}
