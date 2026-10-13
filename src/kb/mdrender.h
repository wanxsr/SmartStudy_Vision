// ===== Markdown 子集渲染器（知识文档页与总览页共用）=====
//        输入是本项目"规范源"Markdown（Obsidian 风味，生成端由 DocExport/LLM 提示词控制），
//        输出深色主题 HTML（QTextBrowser 直接 setHtml）。支持子集（生成端可控原则）：
//          · #/##/### 标题        · > 引用
//          · - 列表 + 前导缩进    · **加粗**
//          · | 管道表格（含 |---| 分隔行）
//          · ``` 代码围栏（公式载体，等宽深底）
//          · ![alt](rel) 图片（baseDir 非空时解析为 file:/// 本地路径；空=占位）
//          · > [!question] / > [!success]- callout（自测题：题干正常/答案灰斜体；
//            Obsidian 端同源原生折叠）
//          · [文本](zhiying://…) 链接（锚点原样透出，消费端拦截协议）
//          · 裸 [MM:SS]/[H:MM:SS] 时间戳 → #t=秒 锚点（旧稿兼容）
//        纯函数、无 IO，供 tools/doc_html_selftest.sh 抽取自测。
#ifndef MDRENDER_H
#define MDRENDER_H

#include <QString>

namespace MdRender {

// md：规范源文本；baseDir：相对图片引用的解析基目录（空=图片渲染为占位）
QString toHtml(const QString &md, const QString &baseDir = QString());

} // namespace MdRender

#endif // MDRENDER_H
