// ===== BGM 事件门判定自测 =====
// 用例覆盖：正样本（<|BGM|>）、不拦的事件（Sing=歌词是内容/Laughter/Applause/Speech）、
// 负样本（情绪/语言标记）、边界（空串=字段缺失、大小写、多余空白与杂字）。
#include "bgm_event_tag_inline.h"

#include <QString>
#include <cstdio>

int main()
{
    struct Case
    {
        const char *tag;
        bool expect;
        const char *note;
    };
    const Case cases[] = {
        {"<|BGM|>", true, "背景音乐标记：整窗丢弃"},
        {"<|Speech|>", false, "语音：正常转写"},
        {"<|Sing|>", false, "唱歌不拦——歌词转写是内容本质"},
        {"<|Laughter|>", false, "笑声不拦（后续可接断点检测）"},
        {"<|Applause|>", false, "掌声不拦"},
        {"<|Speech_Noise|>", false, "说话噪声保守不拦，仍走 silencedetect 门限"},
        {"<|NEUTRAL|>", false, "情绪标记不是事件标签"},
        {"<|zh|>", false, "语言标记不是事件标签"},
        {"<|EMO_UNKNOWN|>", false, "未知情绪不拦"},
        {"", false, "event 字段缺失（旧版导出）→ 维持原行为"},
        {"<|bgm|>", false, "大小写敏感：须与词表标记精确一致"},
        {" <|BGM|>", false, "前导空格不匹配（sherpa 输出无空白）"},
        {"<|BGM|>x", false, "尾部杂字不匹配"},
    };

    int failed = 0;
    for (const Case &c : cases) {
        const bool got = isBgmEventTag(QString::fromUtf8(c.tag));
        std::printf("[%s] %-16s expect=%d got=%d  %s\n", got == c.expect ? "PASS" : "FAIL",
                    c.tag, c.expect, got, c.note);
        if (got != c.expect)
            ++failed;
    }
    std::printf("%d/%d 通过\n", static_cast<int>(sizeof(cases) / sizeof(cases[0])) - failed,
                static_cast<int>(sizeof(cases) / sizeof(cases[0])));
    return failed == 0 ? 0 : 1;
}
