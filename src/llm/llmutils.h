// ===== 本地大模型(llama.cpp)路径定位 =====
//        集中"找 llama-cli / 按关键词找 GGUF 模型"逻辑：
//        设置项(llm/cli、llm/polishModel、llm/summaryModel)优先，
//        留空则在程序目录 tools/llama 自动发现，便于换模型不必改程序。
#ifndef LLMUTILS_H
#define LLMUTILS_H

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

namespace LlmUtils {

// 找 llama-cli.exe：设置 override 优先，其次 tools/llama 各候选目录（含打包后的 exe 旁布局）
QString locateLlamaCli();

// 找 GGUF 模型文件：
//   override 非空且存在 → 直接返回；
//   否则在 tools/llama 目录里，剔除名字含 discardKeywords 的文件后，
//   按 priorityKeywords 顺序取第一个名字含该关键词的模型；都无则取第一个 gguf。
QString locateGguf(const QString &overridePath, const QStringList &priorityKeywords,
                   const QStringList &discardKeywords = {});

// 剥掉 llama-cli 输出里的 ANSI 颜色码（答案首行前会出现 ESC[0m，不剥会挡掉首行匹配）
QString stripAnsi(const QString &s);

// 收集 llama-cli 输出里所有"行号. 文本"（同号取最后一次，防提示词回显干扰；允许缺行）。
// 供 AI 断点识别(aiclipdetector) 过滤"无"等子集使用。
QHash<int, QString> parseNumberedLineMap(const QString &out);

// 从 "行号. 文本" 映射里筛 1..expected 全齐才返回（缺任意行返回空列表表示该批不可信）。
// 供 字幕校对(textpolisher) / 断点打关键词(cliplabeler) 共用。
QVector<QString> parseNumberedLines(const QString &out, int expected);

} // namespace LlmUtils

#endif // LLMUTILS_H