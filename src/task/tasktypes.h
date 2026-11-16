#ifndef TASKTYPES_H
#define TASKTYPES_H

#include <QString>
#include <QVector>

// ===== 批量任务公共类型：任务类型枚举与单条任务的数据结构。

// 任务类型（M6 批量执行 + 汇总/标注操作；M7 导出可作为新类型扩展）
enum class TaskOp
{
    Subtitle, // 生成字幕
    Clip,     // 段落断点检测
    // Summary 为"汇总型"任务（内容总结）：读取该视频已识别字幕交给云端大模型，
    // 只对当前视频触发；若该视频字幕识别未完整（队列/live 字幕任务进行中）则排队等待
    Summary, // 内容总结
    // AiClip 为"识别型"任务（AI 自动断点）：由云端大模型从整片字幕中
    // 自动提取关键断点（第一题/第二题/知识点），产出带标签的断点
    AiClip, // AI 自动断点
    // Polish 为"优化型"任务（AI 优化字幕）：本地 1.5B 模型对整片已识别字幕纠错补标点。
    // 只由用户手动触发（工具菜单 / 课程右键），识别完成后不再自动排优化任务；
    // 因此允许在「已完成」后再次入队（改完字幕想重新校对是常态）
    Polish, // 优化字幕（AI 校对）
    // Denoise 为"处理型"任务（生成降噪音频副本）：ffmpeg 只复制视频流、对音轨做降噪，
    // 产物为临时目录的音频副本（视频画面逐比特不变）。完成后播放器无缝换源（若仍在播放该视频）。
    // 不参与"队列任务阻塞播放"互斥（否则生成期间无法切回该视频）
    Denoise, // 生成降噪音频
    // Knowledge 为"抽取型"任务（知识点抽取）：读该视频的总结与断点交给云端大模型，
    // 提取可跨视频检索的知识点入知识点库。只读型，不参与播放互斥
    Knowledge, // 抽取知识点
    // Cards 为"生成型"任务（知识卡片，内容 Agent）：分段融合（字幕+断点）后把每个
    // 内容分段交给云端大模型产出结构化知识卡片（标题/摘要/关键词/类型），
    // 整批替换该视频的旧分段卡。只读型，不参与播放互斥
    Cards, // 生成知识卡片
    // MindMap 为"生成型"任务（AI 思维导图，知识地图阶段2）：读该视频的总结+知识点+
    // 卡片+断点交给云端大模型整理成层级导图（叶子带时间戳可跳转），结果缓存进
    // mindmap 表。只读型，不参与播放互斥
    MindMap, // 生成思维导图
    // Keyframes 为"挑选型"任务（关键画面）：断点候选帧抓取后交给视觉大模型
    // （glm-4v-flash）挑出对复习最有价值的 3~5 张并写说明，结果进 doc_assets 表
    // （知识文档「关键画面」节）。只读型，不参与播放互斥
    Keyframes, // 挑选关键画面
    // Quiz 为"生成型"任务（自测题）：按整片字幕+卡片标题出问答式自测题，结果进
    // doc_assets 表（知识文档「自测题」节，Obsidian 折叠答案 callout）。
    // 只读型，不参与播放互斥
    Quiz, // 生成自测题
    // Remaster 为"处理型"任务（AI画质副本）：离线重制管线（OpenCV 真链增强+时域降噪，
    // 可选 RIFE 插帧 / Real-ESRGAN 超分）生成临时目录的高画质副本，完成后播放器
    // 无缝换源。产物按配置指纹缓存（同 Denoise 副本语义）。只读源文件，
    // 不参与"队列任务阻塞播放"互斥（生成期间要能切回该视频）
    Remaster, // 生成AI画质副本
    // ParsePdf 为"处理型"任务（解析讲义/论文 PDF）：文本层逐页抽取 + 扫描页视觉 OCR
    // 兜底，逐页文本入 pdf_docs 表（供 AI 问答第三材料源与时刻↔页码对齐）。
    // 任务行 path=视频路径（purge/课程守卫复用）、arg=PDF 绝对路径。只读型，
    // 不参与播放互斥
    ParsePdf, // 解析 PDF（讲义/论文）
    // Translate 为"汇总型"任务（翻译字幕/双语，2026-11-13 自子项目移植）：读该视频
    // 已识别字幕整片分块交云端大模型翻译，译文按条写回字幕存储（Cue.translation，
    // 空串=该条保留原声单语）。等字幕识别完整才可执行（needsCompleteSubtitles）。
    // 只读原文型，不参与播放互斥
    Translate, // 翻译字幕（双语）
    // PaperTranslateWhole 为"生成型"任务（整篇翻译+术语表，P1）：已解析文献逐页
    // 云端翻译（首页先生成术语表持久化 paper_glossary，后续页注入保持跨页术语一致），
    // 产物为原文/译文对照文档入知识库。只读 PDF 型，不参与播放互斥
    PaperTranslateWhole // 整篇翻译（术语表持久化）
};

inline QString taskOpName(TaskOp op)
{
    switch (op) {
    case TaskOp::Subtitle:
        return QStringLiteral("识别字幕");
    case TaskOp::Clip:
        return QStringLiteral("检测标签");
    case TaskOp::Summary:
        return QStringLiteral("内容总结");
    case TaskOp::AiClip:
        return QStringLiteral("AI 自动标签");
    case TaskOp::Polish:
        return QStringLiteral("优化字幕");
    case TaskOp::Denoise:
        return QStringLiteral("生成降噪音频");
    case TaskOp::Knowledge:
        return QStringLiteral("抽取知识点");
    case TaskOp::Cards:
        return QStringLiteral("生成知识卡片");
    case TaskOp::MindMap:
        return QStringLiteral("生成思维导图");
    case TaskOp::Keyframes:
        return QStringLiteral("挑选关键画面");
    case TaskOp::Quiz:
        return QStringLiteral("生成自测题");
    case TaskOp::Remaster:
        return QStringLiteral("生成AI画质副本");
    case TaskOp::ParsePdf:
        return QStringLiteral("解析 PDF");
    case TaskOp::Translate:
        return QStringLiteral("翻译字幕");
    case TaskOp::PaperTranslateWhole:
        return QStringLiteral("整篇翻译");
    }
    return QString();
}

// 该任务是否是有意义的"批量工作"（决定互斥/总数/自动执行参与）
inline bool isBatchOp(TaskOp op)
{
    return op == TaskOp::Subtitle || op == TaskOp::Clip
           || op == TaskOp::Polish || op == TaskOp::Denoise || op == TaskOp::Remaster;
}

// 完成后是否仍允许再次入队。
// 默认规则：同一(视频+操作)已完成过就不再重复执行（避免白跑一遍 CPU/API），
// 失败或已取消仍可重试，右键「清空已完成」后也可重跑。以下类型例外：
//  · 断点类（检测断点 / AI 自动断点）：同一视频本就可能反复检测；
//  · 内容总结：字幕或断点变化后需要重新生成，挡住会让「生成总结」按钮失效；
//  · 生成降噪音频：幂等的缓存生成（副本已在则秒完成）。若被"已完成"挡住，
//    临时副本被系统清理后会再也生成不出来，且它属内部缓存任务而非用户主动发起的工作；
//  · 生成知识卡片：字幕/断点变化后需要重新生成（整批替换语义），挡住会让
//    卡片面板的「生成卡片」按钮失效。
//  · 抽取知识点：材料（总结/卡片/断点）更新后需要重抽（整批替换语义），
//    挡住会让卡片管线刷新出来的知识点补跑失效。
//  · 生成思维导图：总结/知识点/卡片更新后导图即过时，需可重跑刷新（整行替换语义），
//    挡住会让知识页的「生成导图」按钮失效。
//  · 生成AI画质副本：幂等的缓存生成（配置指纹命中则秒完成，同降噪副本），且
//    设置一变缓存键即变必须允许重跑，挡住会让画质页的「生成副本」按钮失效。
//  · 优化字幕：改为手动触发后，用户改完字幕常想重新校对；已完成也须允许再入队。
//  · 解析 PDF：幂等的缓存生成（PDF 未变则秒完成，同降噪副本语义）；PDF 文件被
//    重新导出后（size/mtime 变）旧解析作废，必须允许重新入队解析。
//  · 翻译字幕：改完文本/换目标语言后须可重翻（重跑=整片译文重算替换），已完成也放行。
//  · 整篇翻译：术语表/模型变化后须可重翻（重跑=整篇译文重算替换），已完成也放行。
inline bool repeatableAfterDone(TaskOp op)
{
    return op == TaskOp::Clip || op == TaskOp::AiClip || op == TaskOp::Summary
           || op == TaskOp::Polish || op == TaskOp::Denoise || op == TaskOp::Cards
           || op == TaskOp::Knowledge || op == TaskOp::MindMap || op == TaskOp::Keyframes
           || op == TaskOp::Quiz || op == TaskOp::Remaster || op == TaskOp::ParsePdf
           || op == TaskOp::Translate;
}

// addTasks 的入队结果：added 为实际入队条数；pending/completed 为被跳过的原因计数
// （pending=同项已在排队/执行中，completed=同项已完成且不可重复执行）
struct TaskAddResult
{
    int added = 0;
    int pending = 0;
    int completed = 0;
};

// 任务运行状态。此前状态用中文字符串存储/比较（改一句文案即破坏状态机、
// 无编译期查漏），现改为枚举；界面展示文字统一经 taskStateName() 取得。
enum class TaskState
{
    Queued,    // 排队中
    Running,   // 处理中
    Ok,        // 完成
    Failed,    // 失败
    Cancelled  // 已取消
};

inline QString taskStateName(TaskState s)
{
    switch (s) {
    case TaskState::Queued:
        return QStringLiteral("排队中");
    case TaskState::Running:
        return QStringLiteral("处理中");
    case TaskState::Ok:
        return QStringLiteral("完成");
    case TaskState::Failed:
        return QStringLiteral("失败");
    case TaskState::Cancelled:
        return QStringLiteral("已取消");
    }
    return QString();
}

// 队列中的一条任务
struct TaskItem
{
    int id = 0;            // 全局自增编号，供界面定位行
    QString path;          // 目标视频绝对路径
    TaskOp op = TaskOp::Subtitle;
    TaskState state = TaskState::Queued; // 运行状态（展示文字经 taskStateName）
    QString info;          // 结果/失败说明
    bool live = false;     // 监视型任务（当前视频实时字幕）：只展示进度，不自动执行/不计总数
    QString resultText;    // 成功结果附带文本（内容总结 markdown），发完 taskCompleted 即清空
    QString arg;           // 通用附加参数（AI断点识别的用户关键词，空=默认切分）
    // 前置等待门：同视频这些操作还有排队/执行中的任务时，本任务留在队列等。
    // 前置"失败/被取消"也算解除（材料缺哪类由任务自己报错或降级，不在这里死等）。
    // 空表 = 无门（只受 needsCompleteSubtitles 的字幕门约束）。知识链任务用：
    // 抽取知识点/思维导图等 内容总结+知识卡片 就绪后再跑。
    QVector<TaskOp> waitOps;
};

#endif // TASKTYPES_H
