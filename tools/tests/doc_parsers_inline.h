// GENERATED from src/llm/{quizgenerator,keyframepicker}.cpp — do not edit
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QVector>
#include "docassettypes.h"
#include "keyframepicker.h"

namespace QuizParse { // 头文件声明在 quizgenerator.h（harness 不含它，此处补）
QVector<QuizItem> parseResponse(const QString &text, int maxCount);
}

QVector<QuizItem> QuizParse::parseResponse(const QString &text, int maxCount)
{
    QVector<QuizItem> out;
    const int b = text.indexOf(QLatin1Char('['));
    const int e = text.lastIndexOf(QLatin1Char(']'));
    if (b < 0 || e <= b)
        return out;
    const QJsonArray arr = QJsonDocument::fromJson(text.mid(b, e - b + 1).toUtf8()).array();
    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        QuizItem item;
        item.question = o.value(QStringLiteral("q")).toString().trimmed();
        item.answer = o.value(QStringLiteral("a")).toString().trimmed();
        if (item.question.isEmpty() || item.answer.isEmpty())
            continue;
        // 单行化：题干/答案进 callout 时不能带裸换行破坏 > 前缀结构
        item.question.replace(QLatin1Char('\n'), QLatin1Char(' '));
        item.answer.replace(QLatin1Char('\n'), QLatin1Char(' '));
        out << item;
        if (out.size() >= maxCount)
            break;
    }
    return out;
}
QVector<KeyframePick> KeyframeParse::parsePickResponse(const QString &text, int candidateCount,
                                                       int maxCount)
{
    QVector<KeyframePick> out;
    const int b = text.indexOf(QLatin1Char('['));
    const int e = text.lastIndexOf(QLatin1Char(']'));
    if (b < 0 || e <= b)
        return out;
    const QJsonArray arr = QJsonDocument::fromJson(text.mid(b, e - b + 1).toUtf8()).array();
    // 编号基预判：0 基下标不可能取到 candidateCount；出现即整表为 1 起编号（统一减一，
    // 不做逐条混合判定——那会把 1 起表的前几条错当 0 基吃掉）
    bool oneBased = false;
    for (const auto &v : arr) {
        if (v.toObject().value(QStringLiteral("idx")).toInt() == candidateCount) {
            oneBased = true;
            break;
        }
    }
    QSet<int> seen; // 同一下标去重（模型可能重复推荐）
    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        int cand = o.value(QStringLiteral("idx")).toInt();
        if (oneBased)
            cand -= 1;
        if (cand < 0 || cand >= candidateCount || seen.contains(cand))
            continue;
        KeyframePick pick;
        pick.candidateIndex = cand;
        pick.reason = o.value(QStringLiteral("reason")).toString().trimmed();
        if (pick.reason.isEmpty())
            pick.reason = QStringLiteral("关键内容画面");
        seen.insert(cand);
        out << pick;
        if (out.size() >= maxCount)
            break;
    }
    return out;
}
