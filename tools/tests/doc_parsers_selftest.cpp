// ===== 自测题/关键画面 解析自测（离线 harness）=====
// 校验对象：从 src/llm/{quizgenerator,keyframepicker}.cpp 抽出的真实实现
// （见 gen_doc_parsers.sh）。覆盖：围栏容错/空条目丢弃/单行化/上限截断/
// 下标白名单与 1 起编号容错/重复剔除/超上限截断。
#include <cstdio>

#include "docassettypes.h"
#include "keyframepicker.h"
#include "doc_parsers_inline.h"

static int g_fail = 0;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (cond) {                                                          \
            std::printf("  [OK] %s\n", msg);                                 \
        } else {                                                             \
            std::printf("  [FAIL] %s\n", msg);                               \
            ++g_fail;                                                        \
        }                                                                    \
    } while (0)

int main()
{
    std::printf("== QuizParse::parseResponse ==\n");
    const QVector<QuizItem> quiz = QuizParse::parseResponse(QStringLiteral(
        "```json\n[{\"q\":\"栈的特点？\",\"a\":\"后进先出\"},"
        "{\"q\":\"\",\"a\":\"空题干丢弃\"},"
        "{\"q\":\"带换行\\n的题干\",\"a\":\"答案\\n多行\"}]\n```"), 8);
    CHECK(quiz.size() == 2, "空条目丢弃");
    CHECK(quiz.at(0).question == QStringLiteral("栈的特点？"), "题干取出");
    CHECK(quiz.at(1).question == QStringLiteral("带换行 的题干"),
          "题干换行折叠为空格（callout 结构保护）");
    CHECK(quiz.at(1).answer == QStringLiteral("答案 多行"), "答案换行折叠");
    CHECK(QuizParse::parseResponse(QStringLiteral("不是 JSON"), 8).isEmpty(), "纯文本拒绝");

    const QVector<QuizItem> capped =
        QuizParse::parseResponse(QStringLiteral(
            "[{\"q\":\"1\",\"a\":\"a\"},{\"q\":\"2\",\"a\":\"b\"},{\"q\":\"3\",\"a\":\"c\"}]"), 2);
    CHECK(capped.size() == 2, "上限截断");

    std::printf("== KeyframeParse::parsePickResponse ==\n");
    const QVector<KeyframePick> picks = KeyframeParse::parsePickResponse(QStringLiteral(
        "好的，以下是挑选结果：\n[{\"idx\":0,\"reason\":\"板书完整\"},"
        "{\"idx\":1,\"reason\":\"公式推导关键步\"},{\"idx\":1,\"reason\":\"重复剔除\"},"
        "{\"idx\":9,\"reason\":\"越界丢弃\"},{\"idx\":2,\"reason\":\"总结页\"}]"), 5, 5);
    CHECK(picks.size() == 3, "去重/越界剔除后 3 张");
    CHECK(picks.at(0).candidateIndex == 0 && picks.at(0).reason == QStringLiteral("板书完整"),
          "下标与理由取出");

    // 1 起编号容错（候选 3 张：idx 1,2,3 → 0,1,2）
    const QVector<KeyframePick> oneBased = KeyframeParse::parsePickResponse(QStringLiteral(
        "[{\"idx\":1,\"reason\":\"a\"},{\"idx\":2,\"reason\":\"b\"},{\"idx\":3,\"reason\":\"c\"}]"),
        3, 5);
    CHECK(oneBased.size() == 3 && oneBased.at(2).candidateIndex == 2, "1 起编号自动兼容");

    // 上限截断（挑 4 张但 maxCount=3）
    const QVector<KeyframePick> cappedKf = KeyframeParse::parsePickResponse(QStringLiteral(
        "[{\"idx\":0,\"reason\":\"1\"},{\"idx\":1,\"reason\":\"2\"},"
        "{\"idx\":2,\"reason\":\"3\"},{\"idx\":3,\"reason\":\"4\"}]"), 4, 3);
    CHECK(cappedKf.size() == 3, "超上限截断");

    if (g_fail == 0) {
        std::printf("\n全部通过\n");
        return 0;
    }
    std::printf("\n%d 个用例失败\n", g_fail);
    return 1;
}
