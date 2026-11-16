// ===== 画质 Agent =====
// 四部分架构：
//   执行循环   感知(帧统计) → 决策(规则引擎) → 执行(VideoFx 滤镜链) → 自检(增强帧评分)
//   状态机     评估中(AI 逐帧检测) → 已锁定(AI 基调) → 用户微调中(AI 冻结，应用 基调+偏移)；
//              画面大变（场景切换/心跳特征漂移）→ 重回评估中，锁定时叠加用户偏移——
//              形成"AI 定基调 → 用户细修 → 大变重检测 → 偏移保留"的循环
//   规范约束层 决策与执行之间的硬性过滤：范围钳制/过曝保护/锐化降噪上限/
//              每帧参数变化限速/无 GPU 的 CPU 回退
//   协作接口   接收内容 Agent 的重点片段时间戳（AI 自动断点+手动断点），
//              播放位置落在片段内时决策采用更激进的增强参数
// 线程模型：process() 只在 VideoFxWorker 工作线程调用；setKeySegments/applyUserOffsets/
// reset 可从 GUI 线程调用（内部互斥锁保护）；状态流转经 setStateCallback 抛出（工作线程触发）。
#ifndef ENHANCEAGENT_H
#define ENHANCEAGENT_H

#include "frameanalyzer.h"
#include "videoenhancer.h"

#include <QImage>
#include <QPair>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <mutex>

class EnhanceAgent
{
public:
    enum State {
        Evaluating = 0, // AI 检测中（逐帧感知→决策→执行→自检）
        Locked = 1,     // 已锁定（AI 基调参数固定，心跳监测画面变化）
        UserTuning = 2  // 用户微调中（AI 冻结：应用 基调+用户偏移，监测画面等待大变）
    };
    enum Stage { Vivid = 0, Denoise = 1, Tone = 2, Sharpen = 3 };

    // 状态流转回调（工作线程触发）：state / 锁定或当前参数 / 触发原因
    using StateCallback =
        std::function<void(int state, const VideoFx::Options &params, const QString &reason)>;

    EnhanceAgent(); // 速率限制基准清零（Stage 默认强度是 50，不能直接当基准）

    // ---- 执行循环入口（工作线程）----
    // maxDim：传给 VideoFx::apply 的工作分辨率上限。缺省 -1 = 跟随全局实时上限
    //（实时链负载自适应）；离线管线必须传 0（全分辨率）——管线按源分辨率校验输出
    // 帧字节数，默认上限会把 >1920 的源缩帧导致"帧字节数不匹配"整单失败
    QImage process(const QImage &in, qint64 positionMs, int maxDim = -1);

    // ---- 协作接口 / 外部触发（线程安全，GUI 线程可调）----
    void setKeySegments(const QVector<QPair<qint64, qint64>> &segments); // 重点片段(ms)
    // 用户微调（相对 AI 基调的偏移）：锁定/微调态下生效——AI 冻结、应用 基调+偏移；
    // vals[i] >= 0 = 用户绝对强度（0=强制关闭该段）；<0 = 未触碰该段（保留原偏移）。
    void applyUserOffsets(int vivid, int denoise, int tone, int sharpen);
    void clearUserOffsets();  // 清除微调（恢复 AI 基调；设置页「恢复全自动」用）
    bool hasUserOffsets() const { return m_hasOffsets.load(); }
    void reset(const QString &reason);         // 用户调参/跳转等：重回评估中
    void notifySceneChange();                  // 场景切换（由播放器帧差采样统一供给）
    void clearSceneMemory();                   // 换片后清空场景参数记忆

    // 用户偏好学习（手动干预样本持久化，跨会话"越用越懂你"）
    QString preferenceJson() const;
    void loadPreferenceJson(const QString &json);

    void setStateCallback(StateCallback cb);
    int state() const { return m_state.load(); } // 当前状态（徽章查询用）
    VideoFx::Options lastApplied() const; // 最近一帧实际应用的参数（测试/展示用，无锁快照）
    // 最近一次退化诊断（检出块效应/低清模糊时给"建议生成 AI 画质副本"引导），空=无。
    // 工作线程在评估/心跳时刷新；GUI 线程读（互斥锁保护）。
    QString diagnosis() const;

private:
    // 子步骤（仅工作线程调用，除非另注）
    bool inKeySegment(qint64 positionMs);     // 播放位置是否落在重点片段
    // 决策：特征 + 分块统计 → 目标参数（内容分类/局部守卫/阻尼/负反馈/动态上限在此）
    // feedbackCut = 过处理负反馈累计回退量（自检发现增强让过曝/噪声恶化时上调）
    VideoFx::Options decide(const FrameAnalysis::FrameFeatures &f, bool keySeg,
                            const FrameAnalysis::BlockGrid &blocks, int feedbackCut) const;
    // 规范约束层：rangeOnly=true 时不含速率限制（锁定基调结算用）
    VideoFx::Options constrain(const VideoFx::Options &raw,
                               const FrameAnalysis::FrameFeatures &f,
                               bool rangeOnly = false) const;
    // deltaIn = 锁定帧的自检分 − 该帧原始分（"增强了几分"，进锁定原因展示）
    void transitLocked(const VideoFx::Options &params, double score, double deltaIn);
    void transitEvaluating(const QString &reason);                    // →评估中
    void emitState(const QString &reason);

    // ---- 状态机（工作线程写；m_state 原子供 GUI 读）----
    VideoFx::Options m_prev;       // 上一帧实际应用的参数（速率限制基准）
    VideoFx::Options m_locked;     // 锁定参数（AI 基调；微调偏移的基准）
    double m_lockedScore = 0;      // 锁定时的综合分（心跳基准）
    double m_prevScore = 0;        // 上一帧自检分
    bool m_hasPrevScore = false;
    int m_stableCount = 0;         // 综合分连续稳定帧数
    int m_evalFrames = 0;          // 本次评估已处理帧数
    int m_heartbeat = 0;           // 已锁定后的帧计数（心跳节拍）
    int m_retryCount = 0;          // 变好判据不满足时的衰减重评轮数（≤ kMaxRetries）
    double m_targetScale = 1.0;    // 决策目标缩放（衰减重评时 <1：收敛到更保守参数）
    int m_feedbackCut = 0;         // 过处理负反馈累计回退量（增强恶化过曝/噪声时上调）
    FrameAnalysis::FrameFeatures m_lastFeatures; // 最近评估帧的感知特征（记忆/偏好键）
    bool m_hasLastFeatures = false;
    QString m_diagnosis;           // 最近退化诊断（块效应/低清模糊引导，空=无；m_cfgMtx 保护）
    float m_lockedFeats[6] = { 0, 0, 0, 0, 0, 0 }; // 锁定/微调基准特征（输入帧口径，与心跳比较同口径）
    // 用户微调偏移（用户值 − AI 基调值）；大变重检测后叠加到新基调
    int m_userOffsets[4] = { 0, 0, 0, 0 };
    std::atomic<bool> m_hasOffsets { false };
    std::atomic<int> m_state { Evaluating };
    // 最近一帧实际应用参数的无锁快照（4 段强度各 8bit 打包，GUI 轮询读不抢工作线程锁）
    std::atomic<quint32> m_appliedSnapshot { 0 };
    mutable std::mutex m_stateMtx; // 保护以上状态机字段（reset 可从 GUI 线程调）

    // ---- 配置（GUI 写 / 工作线程读，m_cfgMtx 保护）----
    mutable std::mutex m_cfgMtx;
    QVector<QPair<qint64, qint64>> m_segments; // 重点片段（已展开为区间）
    struct PrefSample { float feats[6]; int strength; };
    QVector<PrefSample> m_prefs[4];            // 用户偏好样本（每段独立，决策偏置用）
    StateCallback m_cb;

    // ---- 场景参数记忆（仅工作线程；回看同画面直接秒锁）----
    struct SceneMemEntry { float feats[6]; VideoFx::Options params; double score; };
    QVector<SceneMemEntry> m_sceneMemory;
};

#endif // ENHANCEAGENT_H
