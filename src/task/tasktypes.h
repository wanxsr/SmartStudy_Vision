#ifndef TASKTYPES_H
#define TASKTYPES_H

#include <QString>

// ===== 批量任务公共类型：任务类型枚举与单条任务的数据结构。

// 任务类型（M6 批量执行 + 汇总/标注操作；M7 导出可作为新类型扩展）
enum class TaskOp
{
    Subtitle, // 生成字幕
    Clip,     // 段落断点检测
    Silence, // 静音分析
    // Summary 为"汇总型"任务（内容总结）：读取该视频已识别字幕交给本地 LLM，
    // 只对当前视频触发；若该视频字幕识别未完整（队列/live 字幕任务进行中）则排队等待
    Summary, // 内容总结
    // ClipLabel 为"标注型"任务（AI 断点打关键词）：给当前视频已有断点用本地 LLM
    // 生成主题关键词标签（检测段落断点后自动触发，也可面板按钮重打）
    ClipLabel, // AI 断点打关键词
    // AiDetect 为"识别型"任务（AI 断点识别）：按用户关键词(或默认主题)由本地 LLM
    // 分析整片字幕产出带标签的段落断点（TaskItem.arg 携带用户关键词，空=默认切分）
    AiDetect, // AI 断点识别
    // Polish 为"优化型"任务（AI 优化字幕）：本地 1.5B 模型对整片已识别字幕纠错补标点。
    // 与「生成字幕」成对出现：入队生成字幕时同时排一条优化任务（等待识别完成后执行），
    // 识别被取消 → 配对的优化任务一并移除
    Polish, // 优化字幕（AI 校对）
    // Denoise 为"处理型"任务（生成降噪音频副本）：ffmpeg 只复制视频流、对音轨做降噪，
    // 产物为临时目录的音频副本（视频画面逐比特不变）。完成后播放器无缝换源（若仍在播放该视频）。
    // 不参与"队列任务阻塞播放"互斥（否则生成期间无法切回该视频）
    Denoise // 生成降噪音频
};

inline QString taskOpName(TaskOp op)
{
    switch (op) {
    case TaskOp::Subtitle:
        return QStringLiteral("识别字幕");
    case TaskOp::Clip:
        return QStringLiteral("检测断点");
    case TaskOp::Silence:
        return QStringLiteral("分析静音");
    case TaskOp::Summary:
        return QStringLiteral("内容总结");
    case TaskOp::ClipLabel:
        return QStringLiteral("AI打关键词");
    case TaskOp::AiDetect:
        return QStringLiteral("AI断点识别");
    case TaskOp::Polish:
        return QStringLiteral("优化字幕");
    case TaskOp::Denoise:
        return QStringLiteral("生成降噪音频");
    }
    return QString();
}

// 该任务是否是有意义的"批量工作"（决定互斥/总数/自动执行参与）
inline bool isBatchOp(TaskOp op)
{
    return op == TaskOp::Subtitle || op == TaskOp::Clip || op == TaskOp::Silence
           || op == TaskOp::Polish || op == TaskOp::Denoise;
}

// 任务状态（中文直接用于界面展示）
namespace TaskState {
inline QString queued() { return QStringLiteral("排队中"); }
inline QString running() { return QStringLiteral("处理中"); }
inline QString ok() { return QStringLiteral("完成"); }
inline QString fail() { return QStringLiteral("失败"); }
inline QString cancelled() { return QStringLiteral("已取消"); }
}

// 队列中的一条任务
struct TaskItem
{
    int id = 0;            // 全局自增编号，供界面定位行
    QString path;          // 目标视频绝对路径
    TaskOp op = TaskOp::Subtitle;
    QString state = TaskState::queued(); // 状态文字
    QString info;          // 结果/失败说明
    bool live = false;     // 监视型任务（当前视频实时字幕）：只展示进度，不自动执行/不计总数
    QString resultText;    // 成功结果附带文本（内容总结 markdown），发完 taskCompleted 即清空
    QString arg;           // 通用附加参数（AI断点识别的用户关键词，空=默认切分）
};

#endif // TASKTYPES_H
