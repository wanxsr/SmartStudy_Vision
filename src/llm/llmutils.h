// ===== 在线大模型(OpenAI 兼容)请求封装 + SenseVoice 模型发现 =====
//        在线请求：内容总结 / 断点 AI / 字幕校对 / 知识点抽取 / 答疑等所有云端调用
//        共用同一套"构造请求 + 解析响应与错误体"逻辑，避免各处重复
//        （见 postChat/postVisionChat）。本地 llama 通道已于 2026-11-10 移除。
#ifndef LLMUTILS_H
#define LLMUTILS_H

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

class QNetworkReply;

namespace LlmUtils {

// 在线大模型（OpenAI 兼容 chat/completions）公共参数：默认智谱免费 GLM-4-Flash-250414。
// 供内容总结 / 断点 AI 等云端调用共用，避免各处重复端点补全与默认模型逻辑。
QString onlineChatEndpoint(); // 用户 llm/apiBase（空=智谱默认）补全为完整 chat/completions 端点
QString onlineChatModel();    // 用户 llm/apiModel（空=glm-4-flash-250414）

// 视觉调用（扫描页 OCR / 断点画面识别）的独立端点与 Key（设置留空=跟随主 API 配置）。
// 主 API 换 DeepSeek 等纯文本服务时，视觉兜底仍可单独指向视觉服务商（如智谱），
// 文本与视觉两路互不干扰；postVisionChat 已默认接入，调用方无须显式传
QString visionChatEndpoint();
QString visionApiKey();

// 秒 → "H:MM:SS"（不足 1 小时为 "MM:SS"）。提示词时间戳展示共用（总结/断点）。
QString formatDuration(qint64 totalSeconds);

// 列出本机可用的本地模型文件（供设置页下拉选择，空=自动找）：
QStringList availableOnnxModels();   // tools/sherpa 下所有 *.onnx 绝对路径（递归）

// 剥掉 llama-cli 输出里的 ANSI 颜色码（答案首行前会出现 ESC[0m，不剥会挡掉首行匹配）
QString stripAnsi(const QString &s);

// 页码锚点链接化（单一实现，assistantdialog 与 cardspanel 共用——避免历史上
// 时间锚点"四处各抄一份"的口径漂移）：把答案文本里的 [页 N] 换成可点链接
// （href=pdfpage://p/<percent-encoded 候选文档表>?n=N，path 不放 host 以避开
// QUrl 主机名归一化坑，同 cardspanel 的 ms:// 先例）。
// 输入应为已 HTML 转义（且已过时间链接化）的文本——本函数只认字面 [页 N]，
// 与已生成的 <a> 标签互不干扰；docPaths 为候选 PDF 绝对路径表（多份用 | 分隔编码，
// 点击端解析后消歧）。返回仍为 HTML 片段，换行处理归调用方。
QString linkifyPageRefs(const QString &escapedHtml, const QStringList &docPaths);

// 收集在线/本地 LLM 输出里所有"行号. 文本"（同号取最后一次，防提示词回显干扰；允许缺行）。
// 供 AI 自动断点(clipfinder) 过滤"无"等子集使用。
QHash<int, QString> parseNumberedLineMap(const QString &out);

// 解析 "行号. 文本"：全齐直接返回；缺行先尝试合并行恢复，仍缺的行**留空串**（部分
// 采纳——TextPolisher 对空串按不改处理）；一行都找不到才返回空列表=整批失败。
// 供 字幕校对(textpolisher) 使用。
QVector<QString> parseNumberedLines(const QString &out, int expected);

// 合并行恢复：小模型会把短行并进上一条物理行（"…就是2. 质心3. …"），按期望行号
// 顺序定位 "k." 标记切分修复；标记序列不完整则返回空。仅供 parseNumberedLines 回退。
QVector<QString> splitMergedNumberedLines(const QString &text, int expected);

// ---------- 在线对话请求（OpenAI 兼容 chat/completions） ----------
// 仅在 GUI 线程调用（QNetworkAccessManager 归属 GUI 线程）。返回的 reply 可 abort() 中止；
// 对象由本函数在 finished 后 deleteLater 释放（调用方接 QObject::destroyed 做自己的记账）。
// ok 收到模型文本，fail 收到可直接展示的中文原因（含 HTTP 状态与错误体 message）；
// 取消须经 cancelReply()：主动取消静默（两回调都不触发）；**裸 abort() 会被判为
// 传输超时并触发 fail**（超时与取消同错误码，靠 zhi_cancelled 标记区分）。
struct ChatParams
{
    int maxNewTokens = 2048;
    double temperature = 0.3;
    // 重复惩罚（OpenAI 兼容 presence_penalty；仅 >0 时写入请求体）。思维导图等
    // "组织型"任务在低温下实测会塌缩成复读循环（同一 title 重复 365 次直到
    // max_tokens 截断，2026-10-19 真实抓包），升温 + 重复惩罚双管齐下治理。
    double presencePenalty = 0.0;
    int timeoutMs = 120000;
    QString model; // 空 = onlineChatModel()
    // 默认流式。非流式下服务端要等整篇生成完才吐第一个字节，此时传输超时等价于总超时，
    // 长生成会被误杀（实测有 >180s 的挂起）；流式下数据持续在流，超时只用于判定"停滞"。
    bool stream = true;
    // 显式端点（空 = 在线 chat/completions）。常驻 llama-server 等本地服务指向
    // http://127.0.0.1:<port>/v1/chat/completions，与云端共用同一套请求/解析代码。
    QString endpoint;
    // 鉴权 Key（空 = AppSettings::llmApiKey()；本地服务免鉴权，留空且云端未配 Key 则不发头）
    QString apiKey;
    // 错误信息里的服务名（空 = "在线 API"；本地服务传"本地 llama-server"便于排查）
    QString serviceLabel;
    // 云端并发闸（2026-10-16）：免费 Key 并发红线实测 1~2（3 路必 429/1302），批量管线
    //（总结 map/提炼/卡片）置 true 让请求在闸满时排队等槽位（FIFO，槽位释放后自动发出；
    // 排队期间 postChat 返回 nullptr——调用方须容忍空 reply，结果照常经 ok/fail 回调送达）。
    // 用户交互单发（对话窗等）保持 false：闸满照样直发（宁可 429 重试也不让用户干等）。
    // 本地 llama-server（127.0.0.1/localhost）不受闸限制。
    bool queueIfBusy = false;
    // 排队请求的取消句柄（可选，配合 queueIfBusy）：排队期间被置位 → 出队时静默丢弃，
    // 不真正发出请求、两回调都不触发。生成器 stop() 时置位即可撤回还在排队的请求；
    // 已在途的请求取消仍走 cancelReply(m_reply)。
    std::shared_ptr<std::atomic<bool>> cancelFlag;
    // 空返回视为成功（2026-10-21）：字幕校对的稀疏协议下“一行都没错就什么都不输出”
    // 是合法结果；默认 false（空返回仍判“返回为空”失败，总结/导图类空结果无意义）
    bool emptyIsOk = false;
    // 关闭 GLM-4.7/5 系列的思考模式（仅对智谱模型生效）。本产品的提示词与输出预算
    // 是按"非思考模型"设计的；GLM-4.7 默认思考会占用 max_tokens、拖慢批量任务，
    // 严格 JSON / 「行号. 文本」类任务还容易被思考内容带偏。默认关闭。
    bool disableThinking = true;
    // usage token 出参（可选，2026-11-14）：非空时把服务端返回的 usage token 数写回
    // （prompt/completion 分开），ok 回调触发前完成写入——调用方在 ok 里即可安全读。
    // 用途：中英文字符↔token 换算系数的运行时持续校准（深读引擎按字符估 token 路由）。
    qint64 *usagePromptTokens = nullptr;
    qint64 *usageCompletionTokens = nullptr;
};

// 取消/超时的语义（2026-10-13 定案）：经 cancelReply() 的取消＝静默（两回调都不触发，
// 消费端已自行收尾）；**传输超时**（setTransferTimeout）此前与取消同错误码被静默吞掉，
// 消费端 busy 永久卡死、成员 reply 悬垂 UAF（qaagent 实审抓到）——现在超时会走 fail。
// 因此取消请求一律调 cancelReply()，不要裸调 reply->abort()。
void cancelReply(QNetworkReply *reply);

// onDelta 可选：流式时每收到一段增量就回调**累积到当前的全文**（消费端无需自己拼接）。
QNetworkReply *postChat(const QString &prompt, const ChatParams &params,
                        const std::function<void(const QString &)> &ok,
                        const std::function<void(const QString &)> &fail,
                        const std::function<void(const QString &)> &onDelta = {});

// 多模态单次对话：文本 + 逐帧本地 JPEG（base64 data URL，OpenAI 兼容 content 数组）。
// 打不开的图片跳过；model 须显式给（如 glm-4v-flash），空则退回在线文本模型。
QNetworkReply *postVisionChat(const QString &prompt, const QStringList &jpegPaths,
                              const ChatParams &params,
                              const std::function<void(const QString &)> &ok,
                              const std::function<void(const QString &)> &fail,
                              const std::function<void(const QString &)> &onDelta = {});

// 解析一帧 SSE（两条空行之间的原始字节，可含多行；空行/注释行跳过）。
// 取出 delta 文本、是否收到 [DONE]、帧内错误信息。返回该帧是否含 data: 行
// （调用方据此判断响应究竟是不是 SSE）。纯协议解析、不做 IO，便于离线单测。
bool parseSseFrame(const QByteArray &frame, QString *delta, bool *done, QString *error,
                   qint64 *usagePrompt = nullptr, qint64 *usageCompletion = nullptr);

// 从 buf 的 [*pos, ...) 起，切出以空行分隔的完整帧逐帧回调，并把 *pos 推进到已消费处；
// 末尾没有空行收尾的残段**不**消费，留到下次——网络分包会把一帧从中间截断，
// 这是 SSE 解析最容易出错的地方。返回本次切出的帧数。
// 注意：只推进游标、不改 buf，故调用方仍可用整包做非 SSE 的兜底解析。
int drainSseFrames(const QByteArray &buf, int *pos,
                   const std::function<void(const QByteArray &)> &onFrame);

// ---- 模型档位（2026-11-12）----
// QSettings llm/apiTier："free"（默认）= 免费档并发红线实测 2；"paid" = 收费档，
// 放宽并发/块大小以逼近模型上限。云端闸与校对/翻译的分层并发都按此取值；
// 各二进制读各自 QSettings 命名空间（主程序无此键 → 默认 free，行为不变）。
bool cloudTierPaid();
int cloudMaxInFlight();   // 云端并发上限（免费 2 / 收费 6）

} // namespace LlmUtils

#endif // LLMUTILS_H