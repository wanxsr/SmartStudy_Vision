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
    // 时间戳防护：sherpa 对异常音频（强噪声/超短窗）可能输出乱序/负值时间戳——
    // 回跳的 gap 为负会永不断句直到 28 字硬切，且条目 start 取回跳值会产出
    // end<start 的无效 cue（叠加层永不命中、边界合并判定连锁失效）。
    // 先丢弃负值、其余按时间稳定排序再断句
    QVector<TokenItem> items;
    items.reserve(tokens.size());
    for (const TokenItem &t : tokens)
        if (t.startSec >= 0.0)
            items << t;
    std::stable_sort(items.begin(), items.end(),
                     [](const TokenItem &a, const TokenItem &b) {
                         return a.startSec < b.startSec;
                     });
    if (items.isEmpty()) {
        // 时间戳全无效（解析异常）：整窗合成一条保住文本，时间取窗口起点短挂
        Subtitle::Cue c;
        for (const TokenItem &t : tokens)
            c.text += t.text;
        if (!c.text.trimmed().isEmpty()) {
            c.start = startMs;
            c.end = startMs + (windowMs > 0 ? qMin<qint64>(5000, windowMs) : 5000);
            cues << c;
        }
        return cues;
    }
    Subtitle::Cue cur;
    int charCount = 0;
    double lastStart = -10;
    // 拉丁文（英/德/法等）主导判定（lambda 内联：asr_tokens 自测按函数抽取本函数，
    // 须自包含）：非 CJK 字母占可见字符 ≥60% 且 ≥4 个（防 "AI"/纯数字误判）
    auto latinDominant = [](const QString &text) {
        int latin = 0, vis = 0;
        for (const QChar c : text) {
            if (c.isSpace())
                continue;
            ++vis;
            if (c.isLetter() && c.unicode() < 0x2E80)
                ++latin;
        }
        return latin >= 4 && latin * 5 >= vis * 3;
    };
    // ASCII 词字符（字母/数字）——供碎条合并时的拉丁词界空格
    auto wordChar = [](const QChar c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
               || (c >= '0' && c <= '9');
    };
    auto flush = [&](double nextStartSec) {
        if (cur.text.isEmpty())
            return;
        // 条目首尾修整（首 token 的词首空格、尾 token 可能的尾空格）；内部空格
        // 是英文分词信息，保留
        cur.text = cur.text.trimmed();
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
    for (const TokenItem &t : items) {
        const double gap = t.startSec - lastStart;
        // 断句优先级：明显停顿(0.8s) > 满18字后的中停顿(0.4s) > 28字硬上限。
        // 阈值偏宽松——字幕一行更长、节奏更完整，避免碎句。
        // 拉丁文主导的条目按词数断句（软 12 词@0.4s、硬 20 词）：28 个字母 ≈ 5 个单词，
        // 按字数会把英文切成 2~4 词碎句；中文路径阈值完全不变（多语言支持 2026-11-10）
        if (!cur.text.isEmpty()) {
            int words = 0;
            if (latinDominant(cur.text))
                words = cur.text.count(QLatin1Char(' ')) + 1;
            const bool softBreak =
                words > 0 ? (words >= 12 && gap > 0.4) : (charCount >= 18 && gap > 0.4);
            const bool hardBreak = words > 0 ? words >= 20 : charCount >= 28;
            if (gap > 0.8 || softBreak || hardBreak)
                flush(t.startSec);
        }
        if (cur.text.isEmpty()) {
            cur.start = startMs + qint64(t.startSec * 1000);
            cur.end = cur.start;
        }
        // token 原样拼接（词首空格由 runRange 保留，即 sentencepiece 的分词信息，
        // 见该处注释）；flush 时再修整条目首尾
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
        // 碎条阈值按文字系统放大：拉丁文 12 可见字符（≈2 短词）算碎条、合并后 ≤70
        // 字符（≈12 词）；中文维持 2 字/24 字原口径（多语言支持 2026-11-10）
        const bool latinC = latinDominant(c.text);
        const int smallThresh = latinC ? 12 : 2;
        const int combThresh = latinC ? 70 : 24;
        if (!mergedOut.isEmpty()
            && (visLen(c.text) <= smallThresh || Subtitle::endsWithOpenClassChar(mergedOut.last().text))
            && visLen(mergedOut.last().text) + visLen(c.text) <= combThresh) {
            // 拼接点两侧都是 ASCII 词字符（如 "…object" + "the center…"，条目切在
            // 词间且各自的词首空格已随 flush 修整掉）→ 补一个词界空格；
            // 中文边界不匹配、原样粘连（asr_tokens 用例锁定 "yc"）
            if (!mergedOut.last().text.isEmpty() && !c.text.isEmpty()
                && wordChar(mergedOut.last().text.back()) && wordChar(c.text.front()))
                mergedOut.last().text += QLatin1Char(' ');
            mergedOut.last().text += c.text;
            mergedOut.last().end = qMax(mergedOut.last().end, c.end);
            continue;
        }
        mergedOut << c;
    }
    return mergedOut;
}
