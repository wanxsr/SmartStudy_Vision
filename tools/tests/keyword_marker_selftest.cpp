// 字幕关键词着色自测（非产品代码）：验证「只给关键词本身着色」的匹配/拼接逻辑。
// 覆盖：无关键词、单/多关键词、重复出现、重叠、大小写、HTML 特殊字符、未命中。
// 用法见 tools/keyword_marker_selftest.sh
#include "keyword_marker_inline.h"

#include <QColor>
#include <QString>
#include <QStringList>

#include <cstdio>

static int g_fail = 0;

static void check(const char *name, const QString &got, const QString &want)
{
    const bool ok = (got == want);
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        std::printf("       got : %s\n", got.toUtf8().constData());
        std::printf("       want: %s\n", want.toUtf8().constData());
        ++g_fail;
    }
}

// 着色 span 的构造必须与被测实现一致，故这里复刻同一格式串（只用于期望值拼装）
static QString hl(const QString &text)
{
    return QStringLiteral("<span style=\"color:#ffd700;\">%1</span>").arg(text);
}

int main()
{
    const QColor gold(QStringLiteral("#FFD700"));

    check("无关键词：原样返回",
          markKeywords(QStringLiteral("今天讲二叉树的遍历"), QStringList(), gold),
          QStringLiteral("今天讲二叉树的遍历"));

    check("单关键词：只包关键词本身",
          markKeywords(QStringLiteral("今天讲二叉树的遍历"), {QStringLiteral("二叉树")}, gold),
          QStringLiteral("今天讲") + hl(QStringLiteral("二叉树")) + QStringLiteral("的遍历"));

    check("多关键词：各自着色",
          markKeywords(QStringLiteral("栈和队列都是线性表"),
                       {QStringLiteral("栈"), QStringLiteral("队列")}, gold),
          hl(QStringLiteral("栈")) + QStringLiteral("和") + hl(QStringLiteral("队列"))
              + QStringLiteral("都是线性表"));

    check("重复出现：全部着色",
          markKeywords(QStringLiteral("队列出队后还是队列"),
                       {QStringLiteral("队列")}, gold),
          hl(QStringLiteral("队列")) + QStringLiteral("出队后还是") + hl(QStringLiteral("队列")));

    check("重叠关键词：长词优先且不重叠",
          markKeywords(QStringLiteral("二叉树的遍历"),
                       {QStringLiteral("二叉树"), QStringLiteral("二叉")}, gold),
          hl(QStringLiteral("二叉树")) + QStringLiteral("的遍历"));

    check("大小写不敏感：英文关键词",
          markKeywords(QStringLiteral("用 Queue 表示队列"),
                       {QStringLiteral("queue")}, gold),
          QStringLiteral("用 ") + hl(QStringLiteral("Queue")) + QStringLiteral(" 表示队列"));

    check("HTML 特殊字符：转义后仍能命中且不错位",
          markKeywords(QStringLiteral("a&lt;b 是小于"), {QStringLiteral("<b")}, gold),
          QStringLiteral("a") + hl(QStringLiteral("&lt;b")) + QStringLiteral(" 是小于"));

    check("未命中：原样返回",
          markKeywords(QStringLiteral("今天讲二叉树的遍历"), {QStringLiteral("哈希表")}, gold),
          QStringLiteral("今天讲二叉树的遍历"));

    check("空关键词：忽略",
          markKeywords(QStringLiteral("今天讲二叉树的遍历"), {QString()}, gold),
          QStringLiteral("今天讲二叉树的遍历"));

    if (g_fail == 0)
        std::printf("\n全部用例通过\n");
    else
        std::printf("\n%d 个用例失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
