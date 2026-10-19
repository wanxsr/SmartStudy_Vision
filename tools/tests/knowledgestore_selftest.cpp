// ===== 知识点/字幕成稿写入回归自测（离线、隔离测试库）=====
// 复现历史 bug：空（null）QString 被 QSqlQuery 绑定成 SQL NULL，撞 NOT NULL 约束：
//   ① knowledge_point.snippet —— 总结行没有时间戳 → snippetNear 返回 null → 整批知识点写不进；
//   ② knowledge_point.source  —— 分来源替换传空来源；
//   ③ subtitle_text.model     —— 识别模型未知（空）→ 整份字幕成稿落不了库。
// 修复要求：这些字段以"非 null 空串"入库，且 replaceFor 全部失败时回滚、不静默清空旧数据。
//
// 构建/运行：bash tools/knowledgestore_selftest.sh
#include "historystore.h"
#include "knowledgestore.h"

#include <QCoreApplication>
#include <QStandardPaths>
#include <QString>
#include <iostream>

static int g_failed = 0;
static void check(const char *name, bool ok)
{
    std::cout << (ok ? "[PASS] " : "[FAIL] ") << name << "\n";
    if (!ok)
        ++g_failed;
}

int main(int argc, char **argv)
{
    // 隔离：Qt 测试模式把 AppDataLocation 重定向到 qttest 子目录，绝不动真实 history.db
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ZhiYingTest"));
    QCoreApplication::setApplicationName(QStringLiteral("KnowledgeStoreSelfTest"));

    const QString path = QStringLiteral("D:/selftest/kb_video.mp4");
    KnowledgeStore::instance().removeFor(path);

    // ① 空 snippet（总结行无时间戳时的真实取值）必须能入库
    KnowledgePoint p;
    p.path = path;
    p.term = QStringLiteral("空片段知识点");
    p.startMs = 0;
    p.snippet = QString(); // null
    p.source = QStringLiteral("summary");
    const int written = KnowledgeStore::instance().replaceFor(path, {p});
    const QVector<KnowledgePoint> stored = KnowledgeStore::instance().pointsFor(path);
    check("replaceFor 写入 1 条", written == 1);
    check("countFor 读到 1 条", KnowledgeStore::instance().countFor(path) == 1);
    check("snippet 非 NULL（空串入库）", !stored.isEmpty() && !stored.first().snippet.isNull());
    check("snippet 内容为空", stored.isEmpty() || stored.first().snippet.isEmpty());

    // ② 分来源替换：source 为空也必须能写、能读
    KnowledgePoint q;
    q.path = path;
    q.term = QStringLiteral("卡片来源知识点");
    q.snippet = QStringLiteral("出处片段");
    const int written2 =
        KnowledgeStore::instance().replaceSourceFor(path, QString(), {q});
    check("replaceSourceFor(空 source) 写入 1 条", written2 == 1);

    // ③ 字幕成稿：model 为空（模型未知）也必须落库
    const QString cues = QStringLiteral("[{\"s\":0,\"e\":1200,\"t\":\"测试\",\"k\":[]}]");
    const bool subWritten = HistoryStore::instance().setSubtitleText(
        path, 12345, 67890, QString(), cues, true, true, false);
    SubtitleTextRecord rec;
    const bool subRead = HistoryStore::instance().subtitleTextFor(path, &rec);
    check("字幕成稿写入成功", subWritten);
    check("字幕成稿可回读", subRead);
    check("model 非 NULL（空串入库）", !rec.model.isNull());

    // 清理测试数据
    KnowledgeStore::instance().removeFor(path);
    HistoryStore::instance().removeSubtitleText(path);

    std::cout << (g_failed == 0 ? "ALL PASS" : "HAS FAILURES") << "\n";
    return g_failed == 0 ? 0 : 1;
}
