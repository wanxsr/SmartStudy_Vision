#include "enhanceagent.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

// ===== 画质 Agent 实现 =====
// 所有可调常量集中在此，调参不用翻实现。

namespace {

// ---- 状态机（帧数驱动：30fps 下 45 帧 ≈ 1.5s；确定性、自测可复现）----
constexpr int kLockMinEvalFrames = 45;       // 最少评估帧数（防止首两帧就锁）
constexpr int kLockStableFrames = 6;         // 连续 N 帧综合分差小于阈值 → 锁定
constexpr double kScoreStableDelta = 1.5;    // 综合分稳定阈值
constexpr int kHeartbeatFrames = 45;         // 已锁定时的心跳间隔（帧）
constexpr double kHeartbeatScoreDelta = 8.0; // 心跳分与锁定分偏差超过 → 解锁

// ---- 场景切换：由播放器帧回调统一采样帧差后调 notifySceneChange()（与断点检测共用一次分析）----

// ---- 决策幅度 / 规范约束边界 ----
constexpr double kKeySegmentBoost = 1.25; // 重点片段内正向调整放大系数
constexpr int kConservativeCap = 60;      // 非重点片段的强度上限（保守参数）
constexpr int kRateLimitStep = 3;         // 每帧每段参数最大变化量（平滑爬坡）
constexpr int kCapVivid = 90;             // 各段硬上限
constexpr int kCapDenoise = 85;
constexpr int kCapTone = 85;
constexpr int kCapSharpen = 75;
constexpr double kOverexposureGuard = 0.03; // 过曝保护：>3% 像素过曝即触发
constexpr int kOverCapTone = 20;            // 过曝时亮度段上限
constexpr int kOverCapVivid = 50;           // 过曝时色彩段上限
constexpr double kNoiseHigh = 8.0;          // 噪点高于此值 → 压住锐化
constexpr int kNoisySharpenCap = 40;
constexpr qint64 kKeySegmentWindowMs = 60000; // 时刻型断点（end<=start）按 60s 窗口

// ---- 场景参数记忆（锁定时记 特征→参数；回看同画面秒锁，免 1.5s 评估期）----
constexpr int kMemMaxEntries = 50;        // 记忆条目上限（FIFO）
constexpr float kMemMatchDist = 0.08f;    // 特征归一化距离小于此视为同一画面
constexpr double kMemScoreMatchDelta = 3.0; // 记忆命中后自检分需与历史分对上才秒锁

// ---- 用户偏好学习（手动干预样本 → 决策偏置，越用越懂你）----
constexpr int kPrefMaxSamples = 60;       // 每段最多样本数（FIFO）
constexpr float kPrefMatchDist = 0.15f;   // 画面特征距离小于此才借用该样本
constexpr double kPrefWeight = 0.6;       // 偏置权重：目标 = 0.6×用户历史 + 0.4×规则
constexpr float kMonoColorfulRatio = 0.03f; // 彩色像素(S>50)占比低于此 → 黑白内容

// ---- 决策的理想区间（与 frameanalyzer 的综合分区间一致）----
constexpr double kIdealBrightLo = 100.0;
constexpr double kIdealContrastLo = 40.0;
constexpr double kIdealSatLo = 0.20;
constexpr double kNoiseLow = 5.0;   // 噪点低于此值不降噪（旧值 3：干净压缩源也恒开降噪 → 抹软）
constexpr double kNoiseFull = 16.0; // 噪点达到此值降噪拉满
constexpr double kSharpLow = 120.0; // 锐度低于此值才锐化
constexpr double kSharpNoiseGuard = 5.0; // 噪点高于此值，仅在本帧降噪启用时才放行锐化
constexpr double kBlockyThresh = 0.30;   // 块效应 ≥ 此值：降噪目标抬到下限以上
constexpr int kBlockyDenoiseFloor = 22;  // 检出块效应时的降噪目标下限
constexpr double kBlurThresh = 0.45;     // 边缘峰值模糊度 ≥ 此值：第二证据链启动锐化

// ---- 决策防过头（"效果不自然"的三道闸）----
constexpr double kDampingFactor = 0.8;  // 决策阻尼：目标改善 80%（欠修正优于过修正，
                                        // 评估期逐帧决策会持续逼近，锁定判据防欠修正被锁死）
constexpr int kCapGoodQuality = 45;     // 画质分级上限：综合分 >65（画质尚可）只轻手
constexpr int kCapPoorQuality = 78;     // 综合分 <40（画质差）才放开（替代旧一刀切 60）
constexpr int kOverprocessStep = 12;    // 过处理负反馈的单步回退量
constexpr int kOverprocessMax = 24;     // 负反馈累计上限
constexpr double kOverprocOverexpDelta = 0.02; // 增强后过曝增量超此值 → 判定过头

// ---- 课件/白底主导判定（主区域感知，取代旧全帧阈值分类）----
constexpr double kSlideDocFrac = 0.30;    // 亮平坦块（PPT 白底）占比 ≥ 此值 → 课件模式
constexpr double kTextEdgeDocFrac = 0.30; // 文字密度块占比 ≥ 此值 → 课件/文档（黑底代码也可识别）
constexpr int kDocToneCap = 45;           // 课件模式亮度段上限（白底场景只做温和暗部提亮）

// ---- 老片发灰/发雾决策（褪色胶片/磁带数字化的主诉：黑位抬升+白位发闷，全片蒙灰）----
// 三路触发，取程度最大者（0~1）：黑路=黑位抬而未黑（灰黑）；白路=白位不够白（乳白）；
// 卡路=主体灰度偏高但不到健康白卡水平、且白位仍在（高光/白字存在）——褪色白卡的
// 两端分位被暗角/白字占住"看似健康"，只有主体中位数暴露发闷。
// 黑白内容不发雾 vivid（灰阶内容补饱和无意义），只提 tone（CLAHE 拉开雾里的小对比）。
// 判定阈值上移到 frameanalyzer.h 与评分侧（compositeScore/hazeLevel）共用同一套口径。
using FrameAnalysis::kHazeBlackOk;
using FrameAnalysis::kHazeBlackAbsent;
using FrameAnalysis::kHazeWhiteOk;
using FrameAnalysis::kHazeWhiteFull;
using FrameAnalysis::kHazeCardMedianLo;
using FrameAnalysis::kHazeCardMedianOk;
using FrameAnalysis::kHazeCardMedianDull;
constexpr int kHazeToneBase = 22;            // 发雾 tone（CLAHE 局部对比）起点
constexpr int kHazeToneSpan = 40;            // tone 随发雾程度增幅（22~62）
constexpr int kHazeVividBase = 14;           // 发雾 vivid（压灰黑/推乳白+补饱和）起点
constexpr int kHazeVividSpan = 22;           // vivid 随发雾程度增幅（14~36）

// ---- 锐化门采样率归一 ----
// Laplacian 方差在"分析图 ≈ 原生分辨率"时被压缩块边/蚊噪垫高（低分辨率源的伪细节），
// 明明发软的 SD 片会因统计虚高而永不锐化。采样率高于此（源长边 ≲800，SD/DVD 档）
// 用加倍门槛。
constexpr double kSharpGateLowRes = 2.0;     // 低分辨率源的锐化门倍率
constexpr double kLowResSampleRatio = 0.4;   // 采样率高于此（近原生采样）视为低分辨率源

// ---- 锁定判据升级：要求"变好"而非仅"稳定"----
constexpr int kEvalMaxFrames = 90;        // 两倍评估窗口（90 帧≈3s）
constexpr double kLockNotWorseDelta = 5.0; // 锁定要求自检分 ≥ 原始帧分 −5（没越评越差；评分模型的惩罚帽（噪25/雾12）让 5 分内的小差距属低信号区——2026-10-18 由 3 放宽，实证 0.11 分之差即卡死锁定）
constexpr double kRetryDecay = 0.85;      // 变好判据不满足时的目标衰减系数
constexpr int kMaxRetries = 2;            // 衰减重评轮数上限（防死循环，之后接受锁定）
constexpr int kHeartbeatParamDrift = 25;  // 心跳参数有效性：当前画面所需决策与锁定参数的最大段差

// 心跳用：画面特征与锁定时的归一化距离阈值（综合分可能互相抵消，特征距离兜底）
constexpr float kHeartbeatFeatDist = 0.10f;

// 无 GPU 时的 CPU 回退策略：当前构建（OpenCV CPU、无 CUDA/OpenCL）恒走 CPU，
// 约束层据此维持既定成本上限——滤镜工作长边 ≤1920、降噪 ≤960（videoenhancer.cpp），
// 感知/自检分析 ≤320。将来若引入硬件加速，只需改这里让约束层放宽。
bool hasHardwareAccel()
{
    return false;
}

// ---- 退化诊断（"附着→检测→重附着→停止"闭环的检测出口）----
// 把"实时增强改善有限"的病灶翻译成用户动作引导（状态栏展示）。
// 块效应要求强度与噪声同时高：合成棋盘/条纹等图案对齐网格也会推高块效应比值，
// 但其平坦区没有噪声——噪声是压缩伪影的伴生证据，叠加条件防误报。
QString buildDiagnosis(const FrameAnalysis::FrameFeatures &f)
{
    if (f.blockiness >= 0.5 && f.noise >= 4.0)
        return QStringLiteral("检出较强块效应（强度 %1）——实时增强改善有限，建议生成 AI 画质副本（课程右键）")
            .arg(f.blockiness, 0, 'f', 2);
    if (f.blur >= 0.6 && f.sampleRatio > 0.9)
        return QStringLiteral("片源模糊（近原生低清采样）——实时增强改善有限，建议生成 AI 画质副本（课程右键）");
    return QString();
}

// 4 段强度各 8bit 打包成一个原子字（0~100 均可容纳），供无锁快照读写
quint32 packSnapshot(const VideoFx::Options &o)
{
    return quint32(o.vivid.strength) | (quint32(o.denoise.strength) << 8)
           | (quint32(o.tone.strength) << 16) | (quint32(o.sharpen.strength) << 24);
}

// 心跳用：画面特征与锁定时的归一化距离（变化幅度大 → 参数不再合适 → 重评估）
// （featDist 已在下方定义，float[6] 对 float[6] 直接可用）

// 按段序号取/设 Options 的强度（微调偏移计算用）
int stageStrength(const VideoFx::Options &o, int i)
{
    switch (i) {
    case 0: return o.vivid.strength;
    case 1: return o.denoise.strength;
    case 2: return o.tone.strength;
    default: return o.sharpen.strength;
    }
}
void setStageStrength(VideoFx::Options *o, int i, int v)
{
    switch (i) {
    case 0: o->vivid.strength = v; break;
    case 1: o->denoise.strength = v; break;
    case 2: o->tone.strength = v; break;
    default: o->sharpen.strength = v; break;
    }
}

// ---- 场景记忆 / 偏好学习的特征归一化（各维尺度差异大，统一压到 0~1）----
constexpr int kFeatDims = 6;
void normalizeFeats(const FrameAnalysis::FrameFeatures &f, float out[kFeatDims])
{
    out[0] = float(f.brightness / 255.0);
    out[1] = float(f.contrast / 128.0);
    out[2] = float(std::min(1.0, f.sharpness / 500.0));
    out[3] = float(std::min(1.0, f.noise / 20.0));
    out[4] = float(f.saturation);
    out[5] = float(f.overexposureRatio);
}
float featDist(const float a[kFeatDims], const float b[kFeatDims])
{
    float sum = 0;
    for (int i = 0; i < kFeatDims; ++i)
        sum += std::abs(a[i] - b[i]);
    return sum / kFeatDims;
}

// 各段目标强度整体缩放（衰减重评用：<1 = 收敛到更保守的参数）
VideoFx::Options scaleTargets(const VideoFx::Options &o, double scale)
{
    VideoFx::Options r = o;
    VideoFx::Stage *st[4] = { &r.vivid, &r.denoise, &r.tone, &r.sharpen };
    for (int i = 0; i < 4; ++i) {
        if (st[i]->on && st[i]->strength > 0)
            st[i]->strength = static_cast<int>(std::lround(st[i]->strength * scale));
        st[i]->on = st[i]->on && st[i]->strength > 0;
    }
    return r;
}

} // namespace

EnhanceAgent::EnhanceAgent()
{
    // Stage 默认 strength=50；速率限制基准必须从 0 起步（首帧才不会跳变）
    for (VideoFx::Stage *s : { &m_prev.vivid, &m_prev.denoise, &m_prev.tone, &m_prev.sharpen }) {
        s->on = false;
        s->strength = 0;
    }
}

// ---------------- 执行循环 ----------------

QImage EnhanceAgent::process(const QImage &in, qint64 positionMs, int maxDim)
{
    if (in.isNull())
        return in;

    std::lock_guard<std::mutex> lk(m_stateMtx);

    // ---- 用户微调中：AI 冻结（基调+偏移），只做低成本画面变化监测 ----
    if (m_state == UserTuning) {
        VideoFx::Options tuned = m_locked;
        for (int i = 0; i < 4; ++i)
            setStageStrength(&tuned, i,
                             std::clamp(stageStrength(m_locked, i) + m_userOffsets[i], 0, 100));
        QImage out = VideoFx::apply(in, tuned, maxDim);
        m_prev = tuned;
        m_appliedSnapshot.store(packSnapshot(tuned));
        // 变化监测：借用自检分析（一次小图分析），特征漂移/场景通知即重回 AI 检测
        if (++m_heartbeat >= kHeartbeatFrames) {
            m_heartbeat = 0;
            const FrameAnalysis::FrameFeatures feats = FrameAnalysis::analyze(in);
            m_lastFeatures = feats; // 保鲜：微调偏好采样/基准取当前画面而非陈旧帧
            float nf[kFeatDims];
            normalizeFeats(feats, nf);
            if (featDist(nf, m_lockedFeats) > kHeartbeatFeatDist) {
                transitEvaluating(QStringLiteral("画面变化大，AI 重新检测（稍后叠加您的微调）"));
            }
        }
        return out;
    }

    // ---- 已锁定：每帧应用 基调(+用户偏移若有) + 低频心跳监测 ----
    if (m_state == Locked) {
        VideoFx::Options applied = m_locked;
        if (m_hasOffsets) {
            for (int i = 0; i < 4; ++i)
                setStageStrength(&applied, i,
                                 std::clamp(stageStrength(m_locked, i) + m_userOffsets[i], 0, 100));
        }
        QImage out = VideoFx::apply(in, applied, maxDim);
        m_prev = applied;
        m_appliedSnapshot.store(packSnapshot(applied));
        if (++m_heartbeat >= kHeartbeatFrames) {
            m_heartbeat = 0;
            // 特征漂移判据必须用输入帧特征：锁定基准（m_lockedFeats）记的就是输入帧
            // 特征，拿增强帧特征去比会因"增强本身改变了特征"（降噪降噪点/提亮抬亮度）
            // 而假性漂移——强降噪场景会锁定→心跳→解锁周期循环、参数反复爬坡。
            FrameAnalysis::BlockGrid blocks;
            const FrameAnalysis::FrameFeatures inFeats = FrameAnalysis::analyze(in, &blocks);
            m_lastFeatures = inFeats; // 保鲜：微调偏好采样/记忆键取当前画面而非陈旧帧
            {
                const QString d = buildDiagnosis(inFeats);
                std::lock_guard<std::mutex> lk2(m_cfgMtx);
                m_diagnosis = d;
            }
            float nf[kFeatDims];
            normalizeFeats(inFeats, nf);
            // 增强帧只算自检分（与锁定分同口径：都是增强后画面的分）
            const double score =
                FrameAnalysis::compositeScore(FrameAnalysis::analyze(out));
            // 参数有效性：当前画面所需的决策与锁定参数已明显不同 → 重评估
            const VideoFx::Options want = constrain(
                decide(inFeats, false, blocks, m_feedbackCut), inFeats, /*rangeOnly=*/true);
            int maxDiff = 0;
            const VideoFx::Stage *w[4] = { &want.vivid, &want.denoise, &want.tone,
                                           &want.sharpen };
            const VideoFx::Stage *l[4] = { &m_locked.vivid, &m_locked.denoise, &m_locked.tone,
                                           &m_locked.sharpen };
            for (int i = 0; i < 4; ++i)
                maxDiff = std::max(maxDiff, std::abs(w[i]->strength - l[i]->strength));
            if (std::abs(score - m_lockedScore) > kHeartbeatScoreDelta
                || featDist(nf, m_lockedFeats) > kHeartbeatFeatDist
                || maxDiff > kHeartbeatParamDrift)
                transitEvaluating(QStringLiteral("心跳检测：画面变化或参数不再合适，重新评估"));
        }
        return out;
    }

    // ---- 评估中：完整执行循环 ----

    // 感知：当前帧统计特征（含 4×4 分块，识别局部问题；同时作为场景记忆/偏好指纹）
    FrameAnalysis::BlockGrid blocks;
    const FrameAnalysis::FrameFeatures feats = FrameAnalysis::analyze(in, &blocks);
    m_lastFeatures = feats;
    m_hasLastFeatures = true;
    {
        // 退化诊断刷新（块效应/低清模糊 → 用户引导）
        const QString d = buildDiagnosis(feats);
        std::lock_guard<std::mutex> lk2(m_cfgMtx);
        m_diagnosis = d;
    }

    // 场景记忆命中：画面特征与历史锁定画面一致 → 直接采用历史参数（回看/回跳秒锁）
    if (!m_sceneMemory.isEmpty()) {
        float nf[kFeatDims];
        normalizeFeats(feats, nf);
        const SceneMemEntry *best = nullptr;
        float bestDist = kMemMatchDist;
        for (const SceneMemEntry &e : m_sceneMemory) {
            const float d = featDist(nf, e.feats);
            if (d < bestDist) {
                bestDist = d;
                best = &e;
            }
        }
        if (best) {
            const VideoFx::Options safe = constrain(best->params, feats);
            QImage out = VideoFx::apply(in, safe, maxDim);
            m_prev = safe;
            m_appliedSnapshot.store(packSnapshot(safe));
            const double inScore = FrameAnalysis::compositeScore(feats);
            const double score = FrameAnalysis::compositeScore(FrameAnalysis::analyze(out));
            // 自检分与历史分对上 → 秒锁；对不上（画面似是而非/参数被改）→ 走正常评估
            if (std::abs(score - best->score) <= kMemScoreMatchDelta) {
                transitLocked(safe, score, score - inScore);
                return out;
            }
        }
    }

    // 决策：特征 → 目标参数（重点片段内更激进；分块数据用于局部过曝/背光守卫；
    // m_targetScale <1 = 衰减重评中的保守目标；m_feedbackCut = 过处理负反馈回退量）
    VideoFx::Options target =
        decide(feats, inKeySegment(positionMs), blocks, m_feedbackCut);
    if (m_targetScale < 1.0)
        target = scaleTargets(target, m_targetScale);

    // 规范约束层：硬性过滤（范围/过曝/上限/限速/手动干预）
    const VideoFx::Options safe = constrain(target, feats);

    // 执行：构建并应用滤镜链（OpenCV 实时链，参数可经 toFfmpegChain 生成等价 FFmpeg 串）
    QImage out = VideoFx::apply(in, safe, maxDim);
    m_prev = safe;
    m_appliedSnapshot.store(packSnapshot(safe)); // 无锁快照供 GUI 展示

    // 自检：增强帧综合分 + 状态机稳定判定 + 过处理负反馈
    const FrameAnalysis::FrameFeatures outFeats = FrameAnalysis::analyze(out);
    const double score = FrameAnalysis::compositeScore(outFeats);
    // 过处理负反馈：增强让过曝恶化 → 累计回退量上调（下轮决策生效，防持续过头）。
    // 只判过曝不判噪声：暗部提亮（lift/CLAHE）本来就会放大画面上可测的噪点，
    // 那是提亮的物理必然而非过头，拿它回退会与提亮目标互相打架导致永不锁定。
    // （CLAHE 的噪声放大改由 constrain 的"噪声感知亮度帽"在决策侧收口——2026-10-18）
    if (outFeats.overexposureRatio - feats.overexposureRatio > kOverprocOverexpDelta) {
        m_feedbackCut = std::min(kOverprocessMax, m_feedbackCut + kOverprocessStep);
    } else if (m_feedbackCut > 0) {
        m_feedbackCut = std::max(0, m_feedbackCut - 2);
    }

    ++m_evalFrames;
    if (m_hasPrevScore && std::abs(score - m_prevScore) < kScoreStableDelta)
        ++m_stableCount;
    else
        m_stableCount = 0;
    m_prevScore = score;
    m_hasPrevScore = true;

    // 锁定判据：稳定（连续 N 帧分差小）**且不变好不恶化**（≥ 原始帧分 −3）。
    // 只看稳定会锁死平庸/过头参数——限速爬坡下 45 帧后几乎必然"稳定"。
    // "不变差"基准 = **当前原始帧自己的综合分**（2026-10-18 由"冷工作区首帧分"改来）：
    // 首帧分携带爬坡期任意参数/工作区冷启动的偶然性（实测暗帧场景 8.45 vs 6.21 两缘之差
    // 决定永锁/永 unlocking），原始帧分才是"增强有没有把画面弄差"的语义正确的参照；
    // 且暗场等"提亮必然放大噪点"的场景有确定性的收敛目标（把力度收敛到代价可接受处即锁）。
    const double inScore = FrameAnalysis::compositeScore(feats);
    const bool notWorse = score >= inScore - kLockNotWorseDelta;
    if (m_evalFrames >= kLockMinEvalFrames && m_stableCount >= kLockStableFrames && notWorse) {
        // 锁定基调 = 决策目标的完整约束、不含过渡期速率限制中间值（避免爬坡中途锁定污染基调）；
        // 锁定后从基调重新限速过渡，画面平滑收敛
        VideoFx::Options settled = constrain(target, feats, /*rangeOnly=*/true);
        transitLocked(settled, score, score - inScore);
    } else if (m_evalFrames >= kEvalMaxFrames) {
        // 两倍窗口仍不满足"变好"（参数在让画面变差/无效）：目标衰减重评，
        // 最多 kMaxRetries 轮后接受当前参数（防死循环）
        if (m_retryCount < kMaxRetries) {
            ++m_retryCount;
            m_targetScale *= kRetryDecay;
            m_stableCount = 0;
            m_evalFrames = 0;
            m_hasPrevScore = false;
            emitState(QStringLiteral("增强效果未达标，目标已收敛重评"));
        } else {
            VideoFx::Options settled = constrain(target, feats, /*rangeOnly=*/true);
            transitLocked(settled, score, score - inScore);
        }
    }

    return out;
}

// ---------------- 状态机流转 ----------------

// 最近一帧实际应用的参数：从原子快照解包（GUI 轮询用，绝不阻塞工作线程）
VideoFx::Options EnhanceAgent::lastApplied() const
{
    const quint32 snap = m_appliedSnapshot.load();
    VideoFx::Options o;
    o.vivid.strength = static_cast<int>(snap & 0xFF);
    o.denoise.strength = static_cast<int>((snap >> 8) & 0xFF);
    o.tone.strength = static_cast<int>((snap >> 16) & 0xFF);
    o.sharpen.strength = static_cast<int>((snap >> 24) & 0xFF);
    o.vivid.on = o.vivid.strength > 0;
    o.denoise.on = o.denoise.strength > 0;
    o.tone.on = o.tone.strength > 0;
    o.sharpen.on = o.sharpen.strength > 0;
    return o;
}

// 最近退化诊断（工作线程写 / GUI 读，m_cfgMtx 保护）
QString EnhanceAgent::diagnosis() const
{
    std::lock_guard<std::mutex> lk(m_cfgMtx);
    return m_diagnosis;
}

void EnhanceAgent::transitLocked(const VideoFx::Options &params, double score, double deltaIn)
{
    m_locked = params; // 恒为 AI 纯基调（用户偏移只在应用时叠加，避免双重叠加）
    m_lockedScore = score;
    // 记录锁定时的画面特征（心跳"画面变化大"判据的基准）
    if (m_hasLastFeatures)
        normalizeFeats(m_lastFeatures, m_lockedFeats);
    m_state = Locked;
    m_heartbeat = 0;
    m_stableCount = 0;
    m_evalFrames = 0;
    m_hasPrevScore = false;
    // 场景记忆：记录 锁定画面特征 → 锁定参数（同画面再次出现时秒锁）
    if (m_hasLastFeatures) {
        SceneMemEntry e;
        normalizeFeats(m_lastFeatures, e.feats);
        e.params = params;
        e.score = score;
        m_sceneMemory.append(e);
        while (m_sceneMemory.size() > kMemMaxEntries)
            m_sceneMemory.removeFirst();
    }
    // 锁定原因带"增强了几分"——效果从感觉变成数字（自检分 − 原始帧分）
    if (deltaIn >= 0)
        emitState(QStringLiteral("参数已锁定（增强 +%1 分）").arg(deltaIn, 0, 'f', 1));
    else
        emitState(QStringLiteral("参数已锁定（增强 −%1 分，已收敛到保守基调）")
                      .arg(-deltaIn, 0, 'f', 1));
}

void EnhanceAgent::transitEvaluating(const QString &reason)
{
    m_state = Evaluating;
    m_stableCount = 0;
    m_evalFrames = 0;
    m_hasPrevScore = false;
    m_heartbeat = 0;
    // 新一轮评估：衰减/负反馈状态归位（新画面从全新目标开始）
    m_targetScale = 1.0;
    m_retryCount = 0;
    m_feedbackCut = 0;
    // m_prev 保留：速率限制让参数从锁定值平滑过渡到新目标，不跳变
    emitState(reason);
}

void EnhanceAgent::reset(const QString &reason)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_heartbeat = 0;
    if (m_state != Evaluating) {
        // 已锁定/用户微调中 → 重回评估（用户偏移保留，新基调锁定后叠加）
        transitEvaluating(reason);
    } else {
        // 已在评估中：只重置稳定计数（如评估期间发生场景切换）
        m_stableCount = 0;
        m_evalFrames = 0;
        m_hasPrevScore = false;
        // 场景切换 = 新内容：衰减/负反馈一并归位
        m_targetScale = 1.0;
        m_retryCount = 0;
        m_feedbackCut = 0;
    }
}

void EnhanceAgent::emitState(const QString &reason)
{
    StateCallback cb;
    // 汇报参数含用户偏移（与实际应用一致，供设置页滑杆跟随）
    VideoFx::Options params = m_locked;
    if (m_hasOffsets) {
        for (int i = 0; i < 4; ++i)
            setStageStrength(&params, i,
                             std::clamp(stageStrength(m_locked, i) + m_userOffsets[i], 0, 100));
    }
    if (m_state == Evaluating)
        params = m_prev;
    {
        std::lock_guard<std::mutex> lk(m_cfgMtx);
        cb = m_cb;
    }
    if (cb)
        cb(m_state.load(), params, reason);
}

// ---------------- 协作接口 ----------------

// 场景切换通知：播放器帧回调统一做帧差采样（与断点检测共用一次分析），命中即调这里。
// 已锁定时回到评估中；评估中则重置稳定计数（防止把转场后的画面误判为"已稳定"）。
void EnhanceAgent::notifySceneChange()
{
    reset(QStringLiteral("场景切换，重新评估"));
}

// 换片后清空场景参数记忆（记忆按视频有效，跨片无意义）
void EnhanceAgent::clearSceneMemory()
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_sceneMemory.clear();
    m_hasLastFeatures = false;
    {
        std::lock_guard<std::mutex> lk2(m_cfgMtx);
        m_diagnosis.clear(); // 换片：上一片的退化诊断对新片无意义
    }
}

void EnhanceAgent::setKeySegments(const QVector<QPair<qint64, qint64>> &segments)
{
    QVector<QPair<qint64, qint64>> norm;
    norm.reserve(segments.size());
    for (const auto &seg : segments) {
        if (seg.first < 0)
            continue;
        qint64 end = qMax(seg.second, seg.first);
        if (end == seg.first) // 时刻型断点：按 start 起 60s 窗口对待
            end = seg.first + kKeySegmentWindowMs;
        norm.append({ seg.first, end });
    }
    std::lock_guard<std::mutex> lk(m_cfgMtx);
    m_segments = norm;
}

bool EnhanceAgent::inKeySegment(qint64 positionMs)
{
    std::lock_guard<std::mutex> lk(m_cfgMtx);
    for (const auto &seg : m_segments) {
        if (positionMs >= seg.first && positionMs < seg.second)
            return true;
    }
    return false;
}

// ---------------- 用户微调（AI 定基调 → 用户偏移 → 大变重检测后叠加）----------------

// 用户微调：vals[i] >= 0 = 用户对该段设置的绝对强度（0=强制关闭该段）；
// vals[i] < 0 = 未触碰，保留原有偏移。任何状态下立即生效：
// 评估中未锁定时以当前实际应用值为基调冻结，不等评估收敛。
// 偏移持久保留：画面大变 → AI 重新检测出新基调 → 新基调 + 偏移继续生效（可再微调）。
void EnhanceAgent::applyUserOffsets(int vivid, int denoise, int tone, int sharpen)
{
    const int vals[4] = { vivid, denoise, tone, sharpen };
    {
        std::lock_guard<std::mutex> lk(m_stateMtx);
        if (m_state == Evaluating)
            m_locked = m_prev; // 评估中：以当前实际应用值为基调，保证微调立即生效

        bool any = false;
        for (int i = 0; i < 4; ++i) {
            if (vals[i] < 0)
                continue; // 未触碰：保留原有偏移
            any = true;
            m_userOffsets[i] = std::clamp(vals[i], 0, 100) - stageStrength(m_locked, i);
            // 偏好学习：记录用户最终值与当时画面特征（越用越懂你的数据来源）
            if (m_hasLastFeatures) {
                PrefSample s;
                normalizeFeats(m_lastFeatures, s.feats);
                s.strength = std::clamp(vals[i], 0, 100);
                std::lock_guard<std::mutex> lk2(m_cfgMtx);
                auto &v = m_prefs[i];
                v.append(s);
                while (v.size() > kPrefMaxSamples)
                    v.removeFirst();
            }
        }
        if (!any)
            return;
        m_hasOffsets = true;
        // 进入微调态：AI 冻结（不评估、不心跳重评）；心跳基准重置为当前画面
        m_state = UserTuning;
        m_heartbeat = 0;
        m_stableCount = 0;
        m_evalFrames = 0;
        m_hasPrevScore = false;
        if (m_hasLastFeatures)
            normalizeFeats(m_lastFeatures, m_lockedFeats);
    }
    emitState(QStringLiteral("用户微调生效，AI 暂停调参（画面大变后将重新检测并叠加您的微调）"));
}

// 清除微调，恢复 AI 基调（设置页「恢复全自动」）
void EnhanceAgent::clearUserOffsets()
{
    {
        std::lock_guard<std::mutex> lk(m_stateMtx);
        if (!m_hasOffsets)
            return;
        for (int i = 0; i < 4; ++i)
            m_userOffsets[i] = 0;
        m_hasOffsets = false;
        if (m_state == UserTuning)
            m_state = Locked; // 回到 AI 基调锁定态（恢复心跳自动监测）
    }
    emitState(QStringLiteral("已恢复 AI 全自动调参"));
}

// ---- 用户偏好持久化（QSettings 存 JSON；跨会话积累用户口味）----

QString EnhanceAgent::preferenceJson() const
{
    QJsonArray arr;
    {
        std::lock_guard<std::mutex> lk(m_cfgMtx);
        for (int i = 0; i < 4; ++i) {
            for (const PrefSample &s : m_prefs[i]) {
                QJsonObject o;
                o.insert(QStringLiteral("stage"), i);
                QJsonArray f;
                for (int k = 0; k < kFeatDims; ++k)
                    f.append(double(s.feats[k]));
                o.insert(QStringLiteral("feats"), f);
                o.insert(QStringLiteral("strength"), s.strength);
                arr.append(o);
            }
        }
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

void EnhanceAgent::loadPreferenceJson(const QString &json)
{
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isArray())
        return;
    std::lock_guard<std::mutex> lk(m_cfgMtx);
    for (int i = 0; i < 4; ++i)
        m_prefs[i].clear();
    const QJsonArray arr = doc.array();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        const int stage = o.value(QStringLiteral("stage")).toInt(-1);
        const QJsonArray f = o.value(QStringLiteral("feats")).toArray();
        if (stage < 0 || stage >= 4 || f.size() < kFeatDims)
            continue;
        PrefSample s;
        for (int k = 0; k < kFeatDims; ++k)
            s.feats[k] = float(f.at(k).toDouble());
        s.strength = std::clamp(o.value(QStringLiteral("strength")).toInt(), 0, 100);
        m_prefs[stage].append(s);
    }
}

void EnhanceAgent::setStateCallback(StateCallback cb)
{
    std::lock_guard<std::mutex> lk(m_cfgMtx);
    m_cb = std::move(cb);
}

// ---------------- 决策（规则引擎）----------------

// 特征不足理想区间的程度 → 该段强度；全部达标 → 近零参数（快速锁定、省 CPU）。
// 亮度/对比度取"信息块"读数（contentBright/Contrast，frameanalyzer 主区域感知）——
// PPT 白底 + 画中画讲师场景，全帧均值会把讲师暗窗的提亮需求完全淹没。
// 内容分类（课件/人像/通用）调整各段倾向；分块统计处理局部问题；
// 阻尼/负反馈/动态上限三道闸防"过头不自然"。
VideoFx::Options EnhanceAgent::decide(const FrameAnalysis::FrameFeatures &f, bool keySeg,
                                      const FrameAnalysis::BlockGrid &blocks,
                                      int feedbackCut) const
{
    // ---- 内容分类（主区域感知版）----
    // 课件/白底主导：亮平坦块（PPT 白底）或文字密度块占比高——黑底代码演示、灰白讲义
    // 也能被文字密度/平坦度抓住（旧全帧阈值分类在这些场景会判错）
    const bool docLike = f.screenFrac >= kSlideDocFrac || f.textEdgeFrac >= kTextEdgeDocFrac;
    // 真人讲解类：彩色占比高 + 噪点明显 → 降噪优先（肤色上锐化易显脏）
    const bool portraitLike = f.colorfulRatio > 0.20 && f.noise > 5.0;

    // 对比度/饱和度不足 → 色彩段（查表点运算，最便宜）。
    // 对比度用信息块读数：白底不再把对比度均值拉高/拉低
    int vivid = 0;
    if (f.contentContrast < kIdealContrastLo)
        vivid = 30 + static_cast<int>(50 * (kIdealContrastLo - f.contentContrast)
                                      / kIdealContrastLo);
    if (f.colorfulRatio >= kMonoColorfulRatio && f.saturation < kIdealSatLo)
        vivid = qMax(vivid, 30 + static_cast<int>(40 * (kIdealSatLo - f.saturation)
                                                 / std::max(0.05, kIdealSatLo)));

    // 亮度不足 → 亮度段（执行层是暗部优先 lift 曲线：白底/高光不动，只提暗部）
    // 用信息块亮度——讲师暗窗 L≈70 也能触发（全帧均值下永远触发不了）
    int tone = 0;
    if (f.contentBright < kIdealBrightLo)
        tone = 25 + static_cast<int>(55 * (kIdealBrightLo - f.contentBright) / kIdealBrightLo);
    // 分块感知：半数以上块偏暗（背光/暗场）而信息区未达阈值时也加强提亮
    if (blocks.darkFrac >= 0.5 && f.contentBright < kIdealBrightLo + 40.0)
        tone = qMax(tone, 30);
    // 分块感知：局部过曝（≥1/4 区域过曝、全局比例却低）同样压住亮度/色彩
    if (blocks.overFrac25 >= 0.25f) {
        tone = std::min(tone, 20);
        vivid = std::min(vivid, 50);
    }

    // 噪点明显 → 降噪段（目标上限压低：过度降噪会把背景抹成塑料感、人物显"贴图"）
    int denoise = 0;
    if (f.noise > kNoiseLow)
        denoise = 20 + static_cast<int>(
                          40 * std::min(1.0, (f.noise - kNoiseLow) / (kNoiseFull - kNoiseLow)));
    // 块效应（网格边界梯度聚集，独立证据链）→ 降噪目标下限：
    // "噪声低块效应高"的源只按噪声算会漏掉降噪，块边界平滑是引导滤波够得着的
    if (f.blockiness >= kBlockyThresh)
        denoise = qMax(denoise, kBlockyDenoiseFloor + static_cast<int>(18 * f.blockiness));

    // 锐度不足且噪点可控 → 锐化段（先降噪后锐化是链序，决策只看当前帧特征）。
    // 门槛按采样率归一：低分辨率源（近原生采样，压缩伪细节垫高方差）用加倍门槛。
    // 锐化守卫反转（2026-11-06）：旧逻辑"输入噪点>5 禁锐化"自相矛盾——锐化跑在
    // 降噪**之后**，降噪已把噪声压掉，输入口径的噪声不该否决后段。现在噪点高时
    // 只有本帧降噪确实启用才放行锐化（降噪未启用的高噪画面仍然禁）。
    // 模糊度（边缘峰值梯度衰减）为第二证据链：Laplacian 方差测"整体高频含量"，
    // 会被压缩伪细节垫高；blur 专测边缘质量，与方差互补。
    const double sharpGate = f.sampleRatio > kLowResSampleRatio
                                 ? kSharpLow * kSharpGateLowRes
                                 : kSharpLow;
    const bool noiseOkForSharpen = f.noise <= kSharpNoiseGuard || denoise > 0;
    int sharpen = 0;
    if (noiseOkForSharpen) {
        if (f.sharpness < sharpGate)
            sharpen = 25 + static_cast<int>(50 * std::min(1.0, (sharpGate - f.sharpness) / sharpGate));
        if (f.blur >= kBlurThresh)
            sharpen = qMax(sharpen,
                           20 + static_cast<int>(
                                    30 * std::min(1.0, (f.blur - kBlurThresh) / (1.0 - kBlurThresh))));
    }

    // ---- 发灰/发雾检测（老片褪色/磁带数字化的主诉）----
    // 黑路：黑位抬而未黑（灰黑）——仅当场景确有暗部且未到"整屏无黑"；
    // 白路：白位不够白（乳白感）；
    // 卡路：整屏浅底（黑位 ≥ 无暗部线）且主体灰度不够白——褪色白卡两端分位都"看似
    // 健康"，只有中位数暴露发闷。发雾主药是 tone（CLAHE 局部对比：雾里的小对比拉开），
    // vivid 压灰黑/推乳白并补褪色流失的饱和（只对彩色内容，灰阶补饱和无意义）。
    double haze = 0.0;
    if (f.blackLevel > kHazeBlackOk && f.blackLevel < kHazeBlackAbsent) {
        haze = std::min(1.0, (f.blackLevel - kHazeBlackOk)
                                 / (kHazeBlackAbsent - kHazeBlackOk));
    }
    if (f.whiteLevel < kHazeWhiteOk) {
        haze = std::max(haze, std::min(1.0, (kHazeWhiteOk - f.whiteLevel)
                                                 / (kHazeWhiteOk - kHazeWhiteFull)));
    }
    if (f.medianLevel >= kHazeCardMedianLo && f.medianLevel < kHazeCardMedianOk
        && f.whiteLevel >= 245.0) {
        haze = std::max(haze,
                        std::min(1.0, (kHazeCardMedianOk - f.medianLevel)
                                          / (kHazeCardMedianOk - kHazeCardMedianDull)));
    }
    if (haze > 0) {
        tone = qMax(tone, kHazeToneBase + static_cast<int>(kHazeToneSpan * haze));
        if (f.colorfulRatio >= kMonoColorfulRatio)
            vivid = qMax(vivid, kHazeVividBase + static_cast<int>(kHazeVividSpan * haze));
    }

    // ---- 内容分类差异化 ----
    if (docLike) {
        // 课件模式：色彩重压且封顶（白底主导下任何对比增益都把近白推成死白，执行层
        // 软肩只是兜底）；亮度只温和档（执行层 lift 曲线不伤白底）。
        // 2026-11-06 撤销"文字密度高时锐化减半"——文字恰是课件最需要锐化的对象，
        // CAS 的软 min/max 在近白区自适应收敛（防过冲是 CAS 的内置特性），旧防振铃
        // 逻辑矫枉过正，是"课件录屏效果差"的主诉之一。
        vivid = std::min(vivid * 4 / 10, 15);
        tone = qMin(tone, kDocToneCap);
        denoise = denoise * 8 / 10; // 录屏压缩块效应适度处理
    } else if (portraitLike) {
        denoise = qMax(denoise, 35); // 肤色降噪优先
        sharpen = sharpen * 7 / 10;  // 人像锐化克制
    }

    int targets[4] = { vivid, denoise, tone, sharpen };

    // 闸① 决策阻尼：目标改善 80%——欠修正优于过修正（评估期逐帧决策持续逼近）
    for (int &t : targets)
        t = static_cast<int>(std::lround(t * kDampingFactor));

    // 闸② 过处理负反馈：增强曾让过曝/噪声恶化 → 各正向段目标回退
    if (feedbackCut > 0) {
        for (int &t : targets)
            t = std::max(0, t - feedbackCut);
    }

    // 用户偏好偏置：该段干预过且画面与历史样本相近时，向用户口味靠拢
    {
        float nf[kFeatDims];
        normalizeFeats(f, nf);
        std::lock_guard<std::mutex> lk(m_cfgMtx);
        for (int i = 0; i < 4; ++i) {
            const auto &samples = m_prefs[i];
            if (samples.isEmpty())
                continue;
            const PrefSample *best = nullptr;
            float bestDist = kPrefMatchDist;
            for (const PrefSample &s : samples) {
                const float d = featDist(nf, s.feats);
                if (d < bestDist) {
                    bestDist = d;
                    best = &s;
                }
            }
            if (best)
                targets[i] = static_cast<int>(std::lround(targets[i] * (1.0 - kPrefWeight)
                                                          + best->strength * kPrefWeight));
        }
    }

    // 闸③ 画质分级动态上限：差画质才放开（好画质下重手是"不自然"的另一主源），
    // 替代旧的一刀切 60；重点片段内更激进（×1.25）
    const double quality = FrameAnalysis::compositeScore(f);
    int cap = kConservativeCap;
    if (quality < 40.0)
        cap = kCapPoorQuality;
    else if (quality > 65.0)
        cap = kCapGoodQuality;
    const double boost = keySeg ? kKeySegmentBoost : 1.0;
    if (keySeg)
        cap = 100;
    auto scale = [boost](int v) { return static_cast<int>(std::lround(v * boost)); };

    VideoFx::Options o;
    o.vivid = { targets[0] > 0, qBound(0, scale(targets[0]), cap) };
    o.denoise = { targets[1] > 0, qBound(0, scale(targets[1]), cap) };
    o.tone = { targets[2] > 0, qBound(0, scale(targets[2]), cap) };
    o.sharpen = { targets[3] > 0, qBound(0, scale(targets[3]), cap) };
    // 课件模式跳过 CLAHE（白底上放大压缩块 = "脏感"来源）；发雾的课件不跳——
    // CLAHE 拉开雾里小对比仍是发雾主药
    o.skipClahe = docLike && haze <= 0.05;
    return o;
}

// ---------------- 规范约束层 ----------------

// 位于决策与执行之间的硬性过滤：保证最终应用的参数永远在安全边界内
VideoFx::Options EnhanceAgent::constrain(const VideoFx::Options &raw,
                                         const FrameAnalysis::FrameFeatures &f,
                                         bool rangeOnly) const
{
    VideoFx::Options out = raw;
    auto capStage = [](VideoFx::Stage &s, int cap) {
        s.strength = std::clamp(s.strength, 0, cap);
        s.on = s.on && s.strength > 0;
    };

    // ① 参数范围限制。CPU 回退（hasHardwareAccel()=false）时同时维持
    //    videoenhancer 内的 1920/960 工作分辨率上限——链内已实现，这里不重复。
    capStage(out.vivid, kCapVivid);
    capStage(out.denoise, kCapDenoise);
    capStage(out.tone, kCapTone);
    capStage(out.sharpen, kCapSharpen);

    // ② 过曝保护：画面已有大面积过曝时禁止再拉亮度/对比度
    if (f.overexposureRatio > kOverexposureGuard) {
        out.tone.strength = std::min(out.tone.strength, kOverCapTone);
        out.vivid.strength = std::min(out.vivid.strength, kOverCapVivid);
        out.tone.on = out.tone.on && out.tone.strength > 0;
        out.vivid.on = out.vivid.on && out.vivid.strength > 0;
    }

    // ③ 锐化上限：噪点高时压住锐化（阈值防勾噪声之外的第二道闸）
    if (f.noise > kNoiseHigh)
        out.sharpen.strength = std::min(out.sharpen.strength, kNoisySharpenCap);
    out.sharpen.on = out.sharpen.on && out.sharpen.strength > 0;

    // ③' 亮度帽（噪声感知，2026-10-18）：CLAHE 会放大画面原有噪点/纹理——合成理想帧
    //    实测 noise 14.4（棋盘纹理计入）、强噪帧 45.4。原始噪点越高亮度力度越收，
    //    阈值取两者之间；与 ③ 的锐化帽同族。
    if (f.noise > 25.0)
        out.tone.strength = std::min(out.tone.strength, 20);
    else if (f.noise > 16.0)
        out.tone.strength = std::min(out.tone.strength, 35);
    out.tone.on = out.tone.on && out.tone.strength > 0;

    // ④ 每帧参数变化速率限制：相对上一实际应用的参数平滑过渡（锁定结算时跳过）
    if (!rangeOnly) {
        VideoFx::Stage *cur[4] = { &out.vivid, &out.denoise, &out.tone, &out.sharpen };
        const VideoFx::Stage *base[4] = { &m_prev.vivid, &m_prev.denoise, &m_prev.tone,
                                          &m_prev.sharpen };
        for (int i = 0; i < 4; ++i) {
            cur[i]->strength = std::max(
                0, base[i]->strength + std::clamp(cur[i]->strength - base[i]->strength,
                                                  -kRateLimitStep, kRateLimitStep));
            cur[i]->on = cur[i]->strength > 0;
        }
    }
    return out;
}
