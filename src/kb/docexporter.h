// ===== 知识文档组稿/导出：把单个视频的「内容总结 + 知识卡片 + 知识点索引 + 知识地图」
//        合并成一份 Markdown 单文件（纯本地组稿，离线可用）。
//        双消费者：①AI 助手窗口的「知识文档」页渲染（助手取代知识模块后的统一展示层）；
//        ②「导出整合文档」按钮落盘 .md。材料来源（全部按视频取，缺哪类就省略哪节）：
//          · 内容总结  HistoryStore::summaryTextFor（带 size/mtime 新鲜度校验）
//          · 知识卡片  CardStore::cardsFor（按时序排序）
//          · 知识点索引 KnowledgeStore::pointsFor（术语/别名/出处时间/片段）
//          · 知识地图  MindMapStore::get → 节点树转缩进大纲（叶子带时间戳）
//        组稿纯函数（不碰 Store 的部分）供 tools/docexporter_selftest.sh 抽取自测。
#ifndef DOCEXPORTER_H
#define DOCEXPORTER_H

#include <QString>
#include <QStringList>

#include "cardstore.h"
#include "docassettypes.h"
#include "knowledgestore.h"
#include "mindmap.h"

namespace DocExport {

// 组稿结果：markdown 为整篇文档文本（Obsidian 风味规范源）；hasContent = 各类材料是否任一非空
// （全空时调用方应提示"还没有可生成的内容"）
struct Content
{
    bool hasContent = false;
    QString markdown;
};

// 收集该视频全部材料并组稿（GUI 线程调用；Store 均为单例）。
// 节序：内容总结 → 知识卡片 → 知识点索引 → 关键画面(AI 挑选) → 知识地图 → 自测题。
// 时间戳统一输出为 [MM:SS](zhiying://open?video=…&t=秒) 链接（应用内/ Obsidian 同源可点）。
Content buildDocument(const QString &videoPath);

// 导出 .md 时把关键画面缩略图拷到 <md所在目录>/thumbs/（返回拷贝张数；
// 资源与文档同目录，Obsidian 导入即完整）
int exportKeyframeAssets(const QString &videoPath, const QString &mdDir);

// 写文件（用户经文件对话框选定路径；失败返回 false，由调用方提示）
bool writeFile(const QString &filePath, const QString &markdown);

// ---- 组稿纯函数（原匿名空间，2026-11-13 收敛为导出：DocumentStore 迁移/派生文档
// ---- 刷新与离线自测共用同一实现，不再各抄一份）----
QString tsLabel(qint64 ms);
QString tsLink(qint64 ms, const QString &videoName);
QString cardToMarkdown(const KnowledgeCard &card, const QString &videoName);
QString pointToMarkdown(const KnowledgePoint &p, const QString &videoName);
QString keyframesToMd(const QVector<KeyframeItem> &items, const QString &videoName);
QString quizToMd(const QVector<QuizItem> &items);
void appendOutlineLines(const MindMap::Node &node, int depth, QStringList *out,
                        const QString &videoName);

} // namespace DocExport

#endif // DOCEXPORTER_H
