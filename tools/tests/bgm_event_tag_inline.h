#include <QString>
// 自动生成：tools/tests/gen_bgm_event_tag.sh 抽取自 sensevoiceengine.cpp，勿手改
bool isBgmEventTag(const QString &eventTag)
{
    return eventTag == QStringLiteral("<|BGM|>");
}
