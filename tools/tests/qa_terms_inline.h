// GENERATED from src/llm/qaagent.cpp — do not edit
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QtGlobal>

constexpr int kMaxTerms = 12;              // 参与检索的词数上限（切词后多为短词，放宽些）

namespace QaTerms {
QStringList splitTerms(const QString &question);
QStringList splitSearchTerms(const QString &text);
}

const QRegularExpression &termSepRegex()
{
    static const QRegularExpression sep(
        QStringLiteral("[\\s，。？！、：；,.?!:;()（）\\[\\]【】\"'…]+"));
    return sep;
}
const QRegularExpression &termStopRegex()
{
    static const QRegularExpression stop(
        QStringLiteral("(为什么|怎么样|是不是|有没有|什么|怎么|怎样|如何|为啥|哪些|哪个|"
                       "哪里|多少|这个|那个|这些|那些|这里|这段|现在|当前|刚才|"
                       "介绍|解释|说明|总结|比较|对比|举例|讲解|讲讲|说说|告诉|了解|"
                       "学习|实现|编写|复习|回顾|请问|帮我|一下|还是|以及|或者|关于|"
                       "对于|还有|老师|视频|课件|课程|"
                       "的|了|是|吗|呢|吧|啊|嘛|哦|和|与|跟|或|及|对|请|讲|说|看|写|"
                       "教|这|那|都|也|再|又|才|就|要|会|能)"));
    return stop;
}

QStringList QaTerms::splitTerms(const QString &question)
{
    QStringList out;
    const auto push = [&out](const QString &s) {
        const QString t = s.trimmed();
        if (t.size() >= 2 && !out.contains(t))
            out << t;
    };
    for (const QString &part : question.split(termSepRegex(), Qt::SkipEmptyParts)) {
        for (const QString &frag : part.split(termStopRegex(), Qt::SkipEmptyParts))
            push(frag);
        if (out.size() >= kMaxTerms)
            break;
    }
    if (out.isEmpty()) {
        // 全被功能词切光（如"讲了啥"）：回退标点切分，保证至少有词可匹配
        for (const QString &t : question.split(termSepRegex(), Qt::SkipEmptyParts)) {
            push(t);
            if (out.size() >= kMaxTerms)
                break;
        }
    }
    return out;
}
QStringList QaTerms::splitSearchTerms(const QString &text)
{
    QStringList out;
    const auto push = [&out](const QString &s) {
        const QString t = s.trimmed();
        if (!t.isEmpty() && !out.contains(t))
            out << t;
    };
    for (const QString &part : text.split(termSepRegex(), Qt::SkipEmptyParts))
        for (const QString &frag : part.split(termStopRegex(), Qt::SkipEmptyParts))
            push(frag);
    return out;
}
