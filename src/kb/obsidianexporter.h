// ===== Obsidian 导出器：把知识卡片同步成 Vault 里的 Markdown 笔记（设计文档第四部分）。
//        纯本地文件操作（离线可用）。每次导出做增量同步：
//          · 内容指纹没变的卡片跳过；变了的重写（标题改名会顺带清理旧文件名）；
//          · 已删除的卡片，对应文件与导出清单一并移除；
//          · 课程总览文件按固定路径整文件对比重写（卡片集合变化才会变内容）。
//        注意：总览里的学习进度 checkbox 在重写时会复位——卡片集合不变就不会重写，
//        用户勾选进度后请避免频繁重新生成卡片（已知边界，写入帮助文档）。
//        绝不触碰 Vault 里的 .obsidian/ 目录与其他用户文件。
#ifndef OBSIDIANEXPORTER_H
#define OBSIDIANEXPORTER_H

#include <QString>
#include <QStringList>

namespace ObsidianExport {

struct Result
{
    int written = 0; // 新写的文件数
    int updated = 0; // 内容变化重写的文件数
    int removed = 0; // 因卡片删除而清理的文件数
    int skipped = 0; // 内容未变跳过的文件数
    QStringList errors;
};

bool configured();        // Vault 目录已设置
QString vaultPath();      // 当前 Vault 根（未配置返回空串）
QString appFolderName();  // Vault 内的应用子文件夹名（"知映"）

// 增量导出该视频的全部卡片 + 课程总览；未配置 Vault 时 Result.errors 给出原因
Result exportVideo(const QString &videoPath);

// 课程移除时调用：删除该视频导出的全部文件（卡片笔记 + 总览 + 空课程目录），
// 并清掉导出清单。返回删除的文件数。
int purgeFiles(const QString &videoPath);

} // namespace ObsidianExport

#endif // OBSIDIANEXPORTER_H
