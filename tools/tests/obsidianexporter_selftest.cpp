// Obsidian 导出自测（离线，全在临时目录）：Vault 未配置报错、全量导出、增量跳过、
// 重新生成后的孤儿清理、删卡清理、purgeFiles 全删。AppSettings 用桩指向临时 Vault。
// 用法见 tools/obsidianexporter_selftest.sh
#include "cardstore.h"
#include "obsidianexporter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QVector>

#include <cstdio>

// ---- AppSettings 桩：obsidianVault 指向临时目录（测试里可改）----
static QString g_vault;
namespace AppSettings {
QString obsidianVault() { return g_vault; }
bool autoExportCards() { return false; }
} // namespace AppSettings

static int g_fail = 0;

static void check(const char *name, bool cond, const QString &detail = QString())
{
    std::printf("[%s] %s%s%s\n", cond ? "PASS" : "FAIL", name,
                detail.isEmpty() ? "" : "  ", detail.toUtf8().constData());
    if (!cond)
        ++g_fail;
}

static KnowledgeCard mkSegment(const QString &title, qint64 startMs)
{
    KnowledgeCard c;
    c.type = KnowledgeCard::Segment;
    c.subType = QStringLiteral("summary");
    c.title = title;
    c.summary = title + QStringLiteral("的摘要内容");
    c.startMs = startMs;
    c.endMs = startMs + 120000;
    c.keywords = {QStringLiteral("测试"), QStringLiteral("知识点")};
    return c;
}

static QString courseDir()
{
    return g_vault + QStringLiteral("/知映/测试课程");
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("SSVObsidianSelfTest"));
    QCoreApplication::setApplicationName(QStringLiteral("Test"));

    const QString videoPath = QDir::temp().filePath(QStringLiteral("ssv_obs_test/测试课程.mp4"));
    CardStore &store = CardStore::instance();
    store.removeFor(videoPath);

    // T1 未配置 Vault → 报错不落盘
    g_vault.clear();
    {
        const auto r = ObsidianExport::exportVideo(videoPath);
        check("T1 未配置 Vault 报错", !r.errors.isEmpty());
    }

    // T2 配置后全量导出：卡片 md + 总览 md；摘要提到另一卡标题 → 生成关联 wikilink
    g_vault = QDir::temp().filePath(QStringLiteral("ssv_obs_vault"));
    QDir(g_vault).removeRecursively();
    {
        KnowledgeCard c1 = mkSegment(QStringLiteral("本课目标"), 0);
        c1.summary = QStringLiteral("介绍课程目标，为动词时态的学习打基础"); // 提到卡2 标题
        store.replaceSegmentCards(videoPath, {c1,
                                              mkSegment(QStringLiteral("动词时态"), 120000)});
        const auto r = ObsidianExport::exportVideo(videoPath);
        check("T2 导出无错误", r.errors.isEmpty(), r.errors.join(QStringLiteral("；")));
        check("T2 新写 2 张卡", r.written == 2, QStringLiteral("written=%1").arg(r.written));
        check("T2 总览已写", r.updated >= 1);
        check("T2 卡片文件存在",
              QFile::exists(courseDir() + QStringLiteral("/00-00-00_本课目标.md"))
                  && QFile::exists(courseDir() + QStringLiteral("/00-02-00_动词时态.md")));
        check("T2 总览文件存在", QFile::exists(g_vault + QStringLiteral("/知映/测试课程_总览.md")));
        // frontmatter 与跳转链接抽检
        QFile f(courseDir() + QStringLiteral("/00-00-00_本课目标.md"));
        const bool opened = f.open(QIODevice::ReadOnly);
        check("T2 卡片文件可打开", opened);
        const QString md = opened ? QString::fromUtf8(f.readAll()) : QString();
        check("T2 frontmatter 含 card_id/title/type", md.contains(QStringLiteral("card_id:"))
                                                           && md.contains(QStringLiteral("title:")));
        check("T2 含 zhiying:// 跳转链接", md.contains(QStringLiteral("zhiying://open?video=")));
        check("T2 含标签", md.contains(QStringLiteral("#测试")));
        // 关联卡片：摘要提到「动词时态」→ 链到该卡文件名（修复回归：曾用文件名匹配致恒空）
        check("T2 关联卡片 wikilink 按标题生成",
              md.contains(QStringLiteral("[[00-02-00_动词时态]]")));
    }

    // T3 内容不变重导 → 全部跳过
    {
        const auto r = ObsidianExport::exportVideo(videoPath);
        check("T3 重导零写入", r.written == 0 && r.updated == 0,
              QStringLiteral("written=%1 updated=%2").arg(r.written).arg(r.updated));
        check("T3 跳过计数 ≥3", r.skipped >= 3);
    }

    // T4 重新生成（标题变化）→ 新文件写出、旧文件名被孤儿清理
    {
        store.replaceSegmentCards(videoPath, {mkSegment(QStringLiteral("新标题卡"), 0),
                                              mkSegment(QStringLiteral("动词时态"), 120000)});
        const auto r = ObsidianExport::exportVideo(videoPath);
        check("T4 重导无错误", r.errors.isEmpty(), r.errors.join(QStringLiteral("；")));
        check("T4 旧标题文件已清理",
              !QFile::exists(courseDir() + QStringLiteral("/00-00-00_本课目标.md")));
        check("T4 新标题文件已写出",
              QFile::exists(courseDir() + QStringLiteral("/00-00-00_新标题卡.md")));
    }

    // T5 删一张卡 → 重导清理其文件
    {
        for (const auto &c : store.cardsFor(videoPath))
            if (c.title == QStringLiteral("新标题卡"))
                store.removeCard(c.id);
        const auto r = ObsidianExport::exportVideo(videoPath);
        check("T5 删卡文件被清理",
              !QFile::exists(courseDir() + QStringLiteral("/00-00-00_新标题卡.md")));
        Q_UNUSED(r);
    }

    // T6 purgeFiles：文件全删 + 课程目录移除
    {
        const int removed = ObsidianExport::purgeFiles(videoPath);
        check("T6 purge 删除 ≥2 个文件", removed >= 2,
              QStringLiteral("removed=%1").arg(removed));
        check("T6 课程目录已移除", !QDir(courseDir()).exists());
        check("T6 总览已删", !QFile::exists(g_vault + QStringLiteral("/知映/测试课程_总览.md")));
        check("T6 导出清单已清", store.manifestFor(videoPath).isEmpty());
    }

    store.removeFor(videoPath);
    QDir(g_vault).removeRecursively();
    std::printf("\n%d 项失败\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
