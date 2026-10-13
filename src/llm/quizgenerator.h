// ===== 自测题生成（云端 GLM）：按整片字幕 + 知识卡片标题出问答式自测题。
//        结果写入 DocAssetStore(quiz)，知识文档「自测题」节以 Obsidian callout 呈现
//        （题干正常渲染、答案折叠；应用内 MdRender 同源渲染）。
//        解析纯函数（QuizParse::parseResponse）供离线自测抽取真实实现。
#ifndef QUIZGENERATOR_H
#define QUIZGENERATOR_H

#include "docassettypes.h"
#include "generationguard.h"
#include "subtitletypes.h"

#include <QObject>
#include <QString>
#include <QVector>

class QNetworkReply;

// 解析纯函数：容忍 ```json 围栏与前后杂文；空题干/空答案的条目丢弃；
// 最多保留 maxCount 题。
namespace QuizParse {
QVector<QuizItem> parseResponse(const QString &text, int maxCount);
}

class QuizGenerator : public QObject
{
    Q_OBJECT
public:
    explicit QuizGenerator(QObject *parent = nullptr);
    ~QuizGenerator() override;

    bool available() const; // 已配在线 API Key 即就绪

    // 出题：count 为目标题数（夹 3~15）；cardTitles 作为出题侧重参考（可空）。
    void generateAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues,
                       const QStringList &cardTitles, int count);

    void stop(); // 中止在跑请求并作废在途结果

signals:
    void finished(const QString &videoPath, const QVector<QuizItem> &items);
    void failed(const QString &videoPath, const QString &reason);
    void stateChanged(const QString &info);

private:
    bool m_busy = false;
    GenerationGuard m_generation;
    QNetworkReply *m_reply = nullptr;
};

#endif // QUIZGENERATOR_H
