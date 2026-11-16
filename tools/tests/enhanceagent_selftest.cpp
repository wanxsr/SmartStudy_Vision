// ===== 画质 Agent 自测（离线，链真实 frameanalyzer/enhanceagent/videoenhancer + OpenCV）=====
// 覆盖：分析器方向性、决策方向、约束钳制/过曝保护/限速、状态机锁定/心跳解锁/
// 场景重置/最少评估帧数、重点片段激进参数、手动干预钉住、toFfmpegChain。
// 用法见 tools/enhanceagent_selftest.sh
#include "enhanceagent.h"
#include "frameanalyzer.h"
#include "videoenhancer.h"

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>

#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <random>

static int g_fail = 0;

static void check(const char *name, bool cond, double detail = 0)
{
    std::printf("[%s] %s  (%.2f)\n", cond ? "PASS" : "FAIL", name, detail);
    if (!cond)
        ++g_fail;
}

static void checkStr(const char *name, bool cond, const char *detail)
{
    std::printf("[%s] %s  (%s)\n", cond ? "PASS" : "FAIL", name, detail);
    if (!cond)
        ++g_fail;
}

// ---- 亮度均值（0~255）----
static double meanLum(const QImage &img)
{
    const QImage m = img.convertToFormat(QImage::Format_Grayscale8);
    double sum = 0;
    for (int y = 0; y < m.height(); ++y) {
        const uchar *l = m.constScanLine(y);
        for (int x = 0; x < m.width(); ++x)
            sum += l[x];
    }
    return sum / (m.width() * m.height());
}

// ---- 合成帧 ----
constexpr int kW = 320, kH = 240;

static QImage makeDark() // 暗画面（亮度约 60，带轻微纹理避免纯平）
{
    QImage img(kW, kH, QImage::Format_RGB888);
    // 2026-10-18：纹理由 60+(x%8) 硬台阶改为平滑正弦+缓坡——原 8px 跳 7 级的确定性
    // 台阶是量化噪声纹理，会被 CLAHE 局部拉伸放大数倍（真实视频暗场没有这种
    // adversarial 纹理），把 T3 的锁定判据推进"提亮必然放大噪声"的死区（AGENTS.md 有案）
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const int v = 58 + int(6.0 * std::sin(x * 0.35)) + y * 6 / kH;
            img.setPixel(x, y, qRgb(v, v, 58 + (y % 8) / 2));
        }
    return img;
}

static QImage makeIdeal() // 中庸亮度 + 适中纹理 + 适中彩色
{
    QImage img(kW, kH, QImage::Format_RGB888);
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> d(-6, 6);
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            const int v = 115 + ((x / 8 + y / 8) % 2) * 24 + d(rng);
            img.setPixel(x, y, qRgb(v, qBound(0, v - 18, 255), qBound(0, v - 36, 255)));
        }
    }
    return img;
}

static QImage makeFlatGray() // 无对比无色彩（对比/饱和度双亏）
{
    QImage img(kW, kH, QImage::Format_RGB888);
    img.fill(qRgb(128, 128, 128));
    return img;
}

static QImage makeNoisy() // 理想画面 + 强噪声
{
    QImage img = makeIdeal();
    std::mt19937 rng(42);
    std::uniform_int_distribution<int> d(-25, 25);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const QRgb p = img.pixel(x, y);
            img.setPixel(x, y, qRgb(qBound(0, qRed(p) + d(rng), 255),
                                    qBound(0, qGreen(p) + d(rng), 255),
                                    qBound(0, qBlue(p) + d(rng), 255)));
        }
    return img;
}

static QImage makeOverexposed() // 15% 纯白 + 85% 暗部（暗+过曝并存，触发过曝保护）
{
    QImage img(kW, kH, QImage::Format_RGB888);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x)
            img.setPixel(x, y, x < kW * 15 / 100 ? qRgb(255, 255, 255) : qRgb(70, 70, 70));
    return img;
}

static QImage makeSceneB() // 与暗灰画面截然不同的高饱和红蓝块（场景切换用）
{
    QImage img(kW, kH, QImage::Format_RGB888);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x)
            img.setPixel(x, y, x < kW / 2 ? qRgb(230, 30, 30) : qRgb(30, 40, 230));
    return img;
}

static QImage makeBrightWhite() // 过亮画面（心跳解锁用：锁定暗帧参数后分数大幅偏离）
{
    QImage img(kW, kH, QImage::Format_RGB888);
    img.fill(qRgb(242, 242, 242));
    return img;
}

static QImage makeDarkNoisyBlurry() // 暗+噪+糊（亮度/降噪/锐化三段全开的重度场景：
{                                   //  增强前后特征差异最大，心跳口径一致性用）
    QImage base = makeDark();
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> d(-15, 15);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const QRgb p = base.pixel(x, y);
            base.setPixel(x, y, qRgb(qBound(0, qRed(p) + d(rng), 255),
                                     qBound(0, qGreen(p) + d(rng), 255),
                                     qBound(0, qBlue(p) + d(rng), 255)));
        }
    // 缩小再放大 = 轻度模糊（锐度低 → AI 会锐化；锐化显著抬高锐度特征）
    return base.scaled(kW / 2, kH / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .scaled(kW, kH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

static QImage makeBwTextured() // 黑白细纹理（对比度达标、无色彩——防"灰淡"误判用例）
{
    QImage img(kW, kH, QImage::Format_RGB888);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const int v = ((x / 8 + y / 8) % 2) ? 190 : 70;
            img.setPixel(x, y, qRgb(v, v, v));
        }
    return img;
}

static QImage makeHazyCard() // 褪色白卡：灰底发闷(L≈210)+白字(L≈250)+暗角环(L≈41)+灰斑(L≈158)
{ // 两端分位被暗角/白字占住"看似健康"，只有主体中位数暴露发闷（80年代教学片实测病理）。
  // 灰斑保证信息区有真实对比（contentContrast≥40），隔离出"发雾 vivid 只对彩色内容"的断言
    QImage img(kW, kH, QImage::Format_RGB888);
    img.fill(qRgb(205, 205, 205));
    for (int y = 50; y < 150; y += 10) // 白色"文字"行（加密到 ≥1% 像素，占住 99% 分位）
        for (int x = 30; x < kW - 30; x += 2)
            img.setPixel(x, y, qRgb(252, 252, 252));
    for (int y = 160; y < 185; ++y) // 灰斑×2（信息区内容）
        for (int x = 60; x < 130; ++x)
            img.setPixel(x, y, qRgb(150, 150, 150));
    for (int y = 160; y < 185; ++y)
        for (int x = 190; x < 260; ++x)
            img.setPixel(x, y, qRgb(150, 150, 150));
    for (int y = 0; y < kH; ++y) // 暗角环（灰 40 非纯黑，不触发黑边剔除）
        for (int x = 0; x < kW; ++x)
            if (x < 6 || x >= kW - 6 || y < 6 || y >= kH - 6)
                img.setPixel(x, y, qRgb(40, 40, 40));
    return img;
}

static QImage makeHealthyCard() // 健康白卡：主体够白（L≈246）——卡路不得触发
{
    QImage img(kW, kH, QImage::Format_RGB888);
    img.fill(qRgb(245, 245, 245));
    return img;
}

static QImage makeWashedColorful() // 褪色彩色场景：中间调青灰大块（黑位抬升+白位发闷）
{ // 40px 大块：8px 细块边缘密度 0.29 会误触发课件分类（textEdge≥0.3），40px 仅 ~0.04
    QImage img(kW, kH, QImage::Format_RGB888);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x)
            img.setPixel(x, y, ((x / 40 + y / 40) % 2) ? qRgb(110, 160, 170)
                                                       : qRgb(70, 120, 130));
    return img;
}

// ---- Agent 驱动工具：连续喂 N 帧 ----
struct Transitions
{
    int count = 0;
    int lastState = EnhanceAgent::Evaluating;
    VideoFx::Options lockedParams;
};

static QImage feed(EnhanceAgent &agent, const QImage &frame, int n, qint64 posMs,
                   Transitions *tr = nullptr)
{
    QImage out;
    for (int i = 0; i < n; ++i)
        out = agent.process(frame, posMs);
    if (tr) {
        // 锁定参数经回调捕获（这里重放一次状态查询兜底）
    }
    return out;
}

int main()
{
    using namespace FrameAnalysis;

    // ================= T1 分析器方向性 =================
    const auto fDark = analyze(makeDark());
    const auto fIdeal = analyze(makeIdeal());
    const auto fNoisy = analyze(makeNoisy());
    const auto fFlat = analyze(makeFlatGray());
    check("T1 暗帧亮度低于理想帧", fDark.brightness < fIdeal.brightness - 30, fDark.brightness);
    check("T1 噪声帧噪点高于理想帧", fNoisy.noise > fIdeal.noise + 2, fNoisy.noise);
    check("T1 平灰帧对比度低于理想帧", fFlat.contrast < fIdeal.contrast - 10, fFlat.contrast);
    check("T1 平灰帧饱和度接近 0", fFlat.saturation < 0.05, fFlat.saturation);
    check("T1 理想帧综合分高于暗帧", compositeScore(fIdeal) > compositeScore(fDark) + 10,
          compositeScore(fIdeal));

    // ================= T2 toFfmpegChain =================
    VideoFx::Options chainOpt;
    chainOpt.vivid = { true, 40 };
    chainOpt.denoise = { true, 50 };
    chainOpt.tone = { true, 50 };
    chainOpt.sharpen = { true, 60 };
    const QString chain = VideoFx::toFfmpegChain(chainOpt);
    checkStr("T2 链含 eq=contrast", chain.contains("eq=contrast"), chain.toUtf8().constData());
    checkStr("T2 链含 hqdn3d", chain.contains("hqdn3d"), "");
    checkStr("T2 链含 eq=gamma", chain.contains("eq=gamma"), "");
    checkStr("T2 链含 cas（2026-10-18 锐化换 CAS）", chain.contains("cas="), "");
    checkStr("T2 全关链为空", VideoFx::toFfmpegChain(VideoFx::Options{}).isEmpty(), "");

    // ================= T3 锁定：同帧重复喂 → 锁定 =================
    {
        EnhanceAgent agent;
        Transitions tr;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            tr.lastState = st;
            ++tr.count;
            if (st == EnhanceAgent::Locked)
                tr.lockedParams = p;
        });
        feed(agent, makeDark(), 60, 100000);
        check("T3 60 帧后进入已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        check("T3 锁定时亮度段已启用", tr.lockedParams.tone.on && tr.lockedParams.tone.strength > 0,
              tr.lockedParams.tone.strength);
        check("T3 只发生一次状态流转（锁定）", tr.count == 1, tr.count);
    }

    // ================= T4 心跳解锁 =================
    {
        EnhanceAgent agent;
        Transitions tr;
        agent.setStateCallback([&](int st, const VideoFx::Options &, const QString &) {
            tr.lastState = st;
            ++tr.count;
        });
        feed(agent, makeDark(), 45, 100000); // 恰好在第 45 帧锁定（心跳计数归零）
        check("T4 前置：已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        feed(agent, makeBrightWhite(), 44, 100000); // 未到心跳帧数
        check("T4 心跳前仍锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        feed(agent, makeBrightWhite(), 10, 100000); // 越过心跳（45 帧间隔）
        check("T4 心跳检测到偏离 → 解锁", agent.state() == EnhanceAgent::Evaluating,
              agent.state());
        check("T4 共两次流转（锁+解锁）", tr.count == 2, tr.count);
    }

    // ================= T5 场景切换重置（外部通知） + 最少评估帧数 =================
    {
        EnhanceAgent agent;
        agent.setStateCallback([&](int st, const VideoFx::Options &, const QString &) {
            Q_UNUSED(st);
        });
        feed(agent, makeDark(), 20, 100000); // 评估中（<45 帧不锁）
        check("T5 前置：评估中", agent.state() == EnhanceAgent::Evaluating, agent.state());
        agent.notifySceneChange(); // 播放器帧差采样判定场景突变 → 外部通知
        feed(agent, makeSceneB(), 29, 100000); // 重置计数，此后 29 帧
        check("T5 场景切换后 29 帧仍评估中", agent.state() == EnhanceAgent::Evaluating,
              agent.state());
        feed(agent, makeSceneB(), 20, 100000); // 凑满最少评估帧数
        check("T5 评估帧数足够后锁定", agent.state() == EnhanceAgent::Locked, agent.state());
    }

    // ================= T6 速率限制：首帧 ≤3，多帧后爬坡到位 =================
    {
        EnhanceAgent agent;
        const QImage dark = makeDark();
        agent.process(dark, 100000);
        const auto p1 = agent.lastApplied();
        check("T6 首帧各段强度 ≤3（限速生效）",
              p1.tone.strength <= 3 && p1.vivid.strength <= 3 && p1.sharpen.strength <= 3,
              p1.tone.strength);
        for (int i = 1; i < 40; ++i)
            agent.process(dark, 100000);
        const auto p40 = agent.lastApplied();
        // 决策阻尼 ×0.8 后的爬坡目标。makeDark 的锯齿纹理（每 8px 落差）边缘密度 ≥0.25
        // → 被内容分类判为课件模式：发雾 tone 目标 62 与提亮目标 42 都被课件帽 45 压住
        // → 45×0.8 = 36（新旧期望同为 36：发雾在课件场景本就该克制）
        check("T6 40 帧后爬坡到决策目标(≈36，课件帽+阻尼)",
              p40.tone.strength >= 32 && p40.tone.strength <= 40, p40.tone.strength);
        check("T6 输出确实变亮", meanLum(agent.process(dark, 100000)) > meanLum(dark) + 6,
              meanLum(agent.process(dark, 100000)) - meanLum(dark));
    }

    // ================= T7 重点片段：片段内参数更激进 =================
    {
        EnhanceAgent keyAgent, plainAgent;
        VideoFx::Options keyLocked, plainLocked;
        keyAgent.setStateCallback([&](int, const VideoFx::Options &p, const QString &) {
            if (keyAgent.state() == EnhanceAgent::Locked)
                keyLocked = p;
        });
        plainAgent.setStateCallback([&](int, const VideoFx::Options &p, const QString &) {
            if (plainAgent.state() == EnhanceAgent::Locked)
                plainLocked = p;
        });
        keyAgent.setKeySegments({ { 0, 30000 } }); // 重点片段 [0s,30s)
        feed(keyAgent, makeDark(), 60, 1000);      // 播放位置在片段内
        feed(plainAgent, makeDark(), 60, 1000);
        check("T7 重点片段内锁定参数更激进",
              keyLocked.tone.strength > plainLocked.tone.strength,
              keyLocked.tone.strength - plainLocked.tone.strength);
        // 片段外回落：同一 Agent，位置跳到片段外重评估
        keyAgent.reset(QStringLiteral("测试：跳出片段"));
        QImage out = makeDark();
        for (int i = 0; i < 60; ++i)
            out = keyAgent.process(makeDark(), 500000);
        // 锁定参数经回调更新——重新读取（借助再次锁定）
        check("T7 片段外重新锁定成功", keyAgent.state() == EnhanceAgent::Locked, keyAgent.state());
        Q_UNUSED(out);
    }

    // ================= T8 用户微调：偏移叠加在基调上（AI 冻结） =================
    {
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, makeDark(), 60, 100000); // AI 锁定基调（亮度段约 42）
        check("T8 前置：已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        const int base = locked.tone.strength;
        const int userTarget = qMin(100, base + 20);
        agent.applyUserOffsets(-1, -1, userTarget, -1); // 用户把亮度调到基调+20
        check("T8 进入用户微调态", agent.state() == EnhanceAgent::UserTuning,
              agent.state());
        feed(agent, makeDark(), 5, 100000);
        check("T8 微调后应用=基调+偏移", agent.lastApplied().tone.strength == userTarget,
              agent.lastApplied().tone.strength);
        // 微调期 AI 冻结：继续喂帧不改变应用值
        feed(agent, makeDark(), 60, 100000);
        check("T8 微调期 AI 冻结", agent.lastApplied().tone.strength == userTarget
                                       && agent.state() == EnhanceAgent::UserTuning,
              agent.lastApplied().tone.strength);
    }

    // ================= T9 过曝保护 =================
    {
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, makeOverexposed(), 60, 100000); // 暗+过曝：决策想要提亮，约束层压住
        check("T9 过曝时亮度段被钳到 ≤20",
              !locked.tone.on || locked.tone.strength <= 20, locked.tone.strength);
    }

    // ================= T10 保守上限 vs 重点片段激进 =================
    {
        EnhanceAgent plain, key;
        VideoFx::Options plainLocked, keyLocked;
        plain.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                plainLocked = p;
        });
        key.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                keyLocked = p;
        });
        key.setKeySegments({ { 0, 60000 } });
        // 用褪色彩色帧（40px 大块，非课件分类）：对比亏损 + 发雾双路 vivid 目标，
        // 且彩色内容发雾 vivid 不被黑白守卫拦——makeIdeal 的 8px 细纹理会被误判课件
        // （vivid×0.4 封 15），flatGray 黑白内容发雾 vivid 恒 0，都测不出增益
        feed(plain, makeWashedColorful(), 60, 1000);
        feed(key, makeWashedColorful(), 60, 1000);
        // 画质分级动态上限：画质尚可（综合分>65 时上限 45）/一般（40~65 → 60）都 ≤78
        check("T10 非重点片段色彩段 ≤ 78", plainLocked.vivid.strength <= 78,
              plainLocked.vivid.strength);
        check("T10 非重点片段色彩段目标已启动（对比+发雾）", plainLocked.vivid.strength >= 35,
              plainLocked.vivid.strength);
        check("T10 重点片段色彩段更激进", keyLocked.vivid.strength > plainLocked.vivid.strength,
              keyLocked.vivid.strength);
    }

    // ================= T11 清除微调恢复全自动 =================
    {
        EnhanceAgent agent;
        feed(agent, makeDark(), 46, 100000);
        agent.applyUserOffsets(-1, -1, 70, -1);
        feed(agent, makeDark(), 3, 100000);
        check("T11 前置：微调态", agent.state() == EnhanceAgent::UserTuning, agent.state());
        agent.clearUserOffsets();
        feed(agent, makeDark(), 3, 100000);
        check("T11 清除后回到锁定态(AI 基调)", agent.state() == EnhanceAgent::Locked,
              agent.state());
        check("T11 应用值回到 AI 基调",
              agent.lastApplied().tone.strength != 70,
              agent.lastApplied().tone.strength);
    }

    // ================= T12 场景记忆：回看同画面秒锁 =================
    {
        EnhanceAgent agent;
        feed(agent, makeDark(), 46, 100000); // 首次评估→锁定（记忆写入）
        check("T12 前置：已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        agent.reset(QStringLiteral("测试：回跳"));
        check("T12 重置后评估中", agent.state() == EnhanceAgent::Evaluating, agent.state());
        feed(agent, makeDark(), 5, 100000); // 记忆命中 → 免 45 帧评估直接锁
        check("T12 记忆命中秒锁", agent.state() == EnhanceAgent::Locked, agent.state());
        // 换片清空记忆后需重新评估
        agent.clearSceneMemory();
        agent.reset(QStringLiteral("测试：换片"));
        feed(agent, makeDark(), 10, 100000);
        check("T12 清空记忆后回到评估中", agent.state() == EnhanceAgent::Evaluating,
              agent.state());
    }

    // ================= T13 黑白内容不加饱和度 =================
    {
        const auto fBw = analyze(makeBwTextured());
        check("T13 黑白帧彩色占比≈0", fBw.colorfulRatio < 0.03, fBw.colorfulRatio);
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, makeBwTextured(), 60, 100000);
        check("T13 黑白内容不触发色彩段（防误判）", !locked.vivid.on || locked.vivid.strength == 0,
              locked.vivid.strength);
    }

    // ================= T14 用户偏好学习：决策向历史口味偏置 =================
    {
        // 微调时若已有画面特征 → 记录偏好样本
        {
            EnhanceAgent agent;
            feed(agent, makeIdeal(), 46, 100000); // 锁定（建立画面特征）
            const QString before = agent.preferenceJson();
            agent.applyUserOffsets(-1, -1, 55, -1);
            check("T14 微调记录偏好样本", before == QStringLiteral("[]")
                                              && !agent.preferenceJson().isEmpty(),
                  0);
        }
        // 载入历史样本（理想画面特征 + 用户亮度=55）→ 规则目标 0 也应偏置到 ≈33
        {
            EnhanceAgent agent;
            const auto f0 = analyze(makeIdeal());
            float nf[6] = { float(f0.brightness / 255.0), float(f0.contrast / 128.0),
                            float(qMin(1.0, f0.sharpness / 500.0)),
                            float(qMin(1.0, f0.noise / 20.0)), float(f0.saturation),
                            float(f0.overexposureRatio) };
            QJsonArray feats;
            for (int k = 0; k < 6; ++k)
                feats.append(double(nf[k]));
            QJsonObject o;
            o.insert(QStringLiteral("stage"), 2);
            o.insert(QStringLiteral("feats"), feats);
            o.insert(QStringLiteral("strength"), 55);
            agent.loadPreferenceJson(
                QString::fromUtf8(QJsonDocument(QJsonArray { o }).toJson(QJsonDocument::Compact)));
            VideoFx::Options locked;
            agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
                if (st == EnhanceAgent::Locked)
                    locked = p;
            });
            feed(agent, makeIdeal(), 60, 100000);
            // makeIdeal 规则目标：对比/饱和亏损（≈66）与发雾 tone（62）阻尼后 ≈50，
            // 偏置 = 0.4×50 + 0.6×55 ≈ 53（画质分级上限浮动给出 51~53 区间）
            check("T14 偏好偏置：亮度段≈53（0.6×55+0.4×规则目标）",
                  locked.tone.on && locked.tone.strength >= 46 && locked.tone.strength <= 58,
                  locked.tone.strength);
        }
    }

    // ================= T15 大变重检测：偏移保留并叠加到新基调 =================
    {
        EnhanceAgent agent, plain; // plain=无微调对照，取 AI 纯基调
        feed(agent, makeDark(), 46, 100000); // 锁定暗画面基调
        const int baseDark = agent.lastApplied().tone.strength;
        agent.applyUserOffsets(-1, -1, qMin(100, baseDark + 15), -1); // 用户 +15
        feed(agent, makeDark(), 3, 100000);
        check("T15 前置：微调生效", agent.lastApplied().tone.strength == baseDark + 15,
              agent.lastApplied().tone.strength);
        agent.notifySceneChange(); // 画面大变 → AI 重检测
        check("T15 大变后回评估", agent.state() == EnhanceAgent::Evaluating, agent.state());
        feed(agent, makeBrightWhite(), 50, 100000); // 新画面锁定新基调
        feed(plain, makeBrightWhite(), 50, 100000); // 对照组跑同一序列
        check("T15 重检测后锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        // 应用值 = 新 AI 基调 + 用户偏移(+15)（偏好偏置可能额外抬高基调，故差 ≥15 即为偏移保留）
        const int diff = agent.lastApplied().tone.strength - plain.lastApplied().tone.strength;
        check("T15 新基调叠加用户偏移(差≥15)", diff >= 15, diff);
    }

    // ================= T16 评估中微调：立即冻结生效（不等评估收敛） =================
    {
        EnhanceAgent agent;
        feed(agent, makeDark(), 10, 100000); // 评估中（<45 帧不锁）
        check("T16 前置：评估中", agent.state() == EnhanceAgent::Evaluating, agent.state());
        const int base = agent.lastApplied().tone.strength;
        agent.applyUserOffsets(-1, -1, base + 12, -1); // 用户在评估期微调
        feed(agent, makeDark(), 2, 100000);
        check("T16 微调立即生效（不等锁定）",
              agent.state() == EnhanceAgent::UserTuning
                  && agent.lastApplied().tone.strength == base + 12,
              agent.lastApplied().tone.strength);
    }

    // ================= T17 主区域感知：PPT 白底 + 画中画讲师暗窗（课件场景对症） =================
    {
        // 合成课件帧：大面积白底（245）+ 黑色文字行 + 右下 1/4 深色讲师窗（~60 带纹理）
        QImage ppt(kW, kH, QImage::Format_RGB888);
        ppt.fill(qRgb(245, 245, 245));
        for (int y = 16; y < kH - 90; y += 16) // 文字行
            for (int x = 20; x < kW - 130; x += 3)
                ppt.setPixel(x, y, qRgb(30, 30, 30));
        for (int y = kH - 90; y < kH; ++y)     // 讲师窗：右下角深色纹理
            for (int x = kW - 120; x < kW; ++x)
                ppt.setPixel(x, y, qRgb(60 + (x % 8), 60 + (y % 8), 60));

        const auto f = analyze(ppt);
        // 旧全帧统计下 brightness≈220（白底绑架）→ 永远不会提亮讲师暗窗；
        // 主区域感知后：白底占比被识别、信息区亮度独立读数
        check("T17 PPT 白底占比被识别（screenFrac≥0.3）", f.screenFrac >= 0.30, f.screenFrac);
        check("T17 信息区亮度远低于全帧（白底不再绑架）",
              f.contentBright < f.brightness - 40.0, f.contentBright - f.brightness);

        // 决策：信息区偏暗 → 亮度段启动；课件模式色彩克制
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, ppt, 60, 100000);
        check("T17 前置：已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        check("T17 亮度段启动（讲师暗窗对症）", locked.tone.on && locked.tone.strength > 0,
              locked.tone.strength);
        check("T17 课件模式色彩克制（≤26）", locked.vivid.strength <= 26,
              locked.vivid.strength);

        // 执行：白底区域像素基本不动（shadow-lift 不伤白底；CLAHE 均匀区近似恒等）
        QImage wOut = VideoFx::apply(ppt, VideoFx::Options{ {}, {}, { true, 50 }, {} });
        auto regionMean = [](const QImage &img, int x0, int y0) {
            const QImage m = img.convertToFormat(QImage::Format_Grayscale8);
            double sum = 0;
            for (int y = y0; y < y0 + 14; ++y)
                for (int x = x0; x < x0 + 14; ++x)
                    sum += m.pixel(x, y) & 0xFF;
            return sum / 196.0;
        };
        const double delta = std::abs(regionMean(wOut, 8, 8) - regionMean(ppt, 8, 8));
        check("T17 白底区域不被提亮（|Δ|≤6）", delta <= 6.0, delta);
    }

    // ================= T18 暗部优先提亮曲线：暗部变亮、白底不动 =================
    {
        QImage dark = makeDark();
        QImage lifted = VideoFx::apply(dark, VideoFx::Options{ {}, {}, { true, 60 }, {} });
        check("T18 暗部被提亮", meanLum(lifted) > meanLum(dark) + 15,
              meanLum(lifted) - meanLum(dark));
        QImage white(kW, kH, QImage::Format_RGB888);
        white.fill(qRgb(245, 245, 245));
        QImage wOut = VideoFx::apply(white, VideoFx::Options{ {}, {}, { true, 60 }, {} });
        check("T18 白底几乎不动（|Δ|≤6）",
              std::abs(meanLum(wOut) - meanLum(white)) <= 6.0,
              meanLum(wOut) - meanLum(white));
    }

    // ================= T19 心跳不假解锁：强增强不改画面时的口径一致性 =================
    // 回归：心跳特征漂移判据的基准是锁定时的"输入帧"特征，比较也必须用输入帧
    // 特征。旧实现拿"增强帧"特征去比——强降噪/提亮本身就改变特征（压噪点/抬
    // 亮度），画面没变也会超漂移阈值 → 锁定→心跳→解锁周期循环、参数反复爬坡。
    {
        EnhanceAgent agent;
        Transitions tr;
        agent.setStateCallback([&](int st, const VideoFx::Options &, const QString &) {
            tr.lastState = st;
            ++tr.count;
        });
        // 暗+噪+糊画面：亮度/降噪/锐化三段全开（增强前后特征差异最大），
        // 静态喂帧排除真实场景变化，纯验"增强本身"不许触发心跳重评估
        feed(agent, makeDarkNoisyBlurry(), 70, 100000); // 留足评估窗口（≥45 帧+稳定判据）
        check("T19 前置：已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        feed(agent, makeDarkNoisyBlurry(), 135, 100000); // 连跨 3 个心跳周期（45 帧/拍）
        check("T19 同画面跨心跳仍锁定", agent.state() == EnhanceAgent::Locked,
              agent.state());
        check("T19 无多余流转", tr.count == 1, tr.count);
    }

    // ================= T20 发雾感知特征：黑白位/中位数（含黑边剔除回归） =================
    {
        // 褪色白卡：暗角环 + 白字占住两端分位，主体发闷只能靠中位数暴露
        const auto fCard = analyze(makeHazyCard());
        check("T20 白卡白位仍在（白字 ≥245，白路不误触发）", fCard.whiteLevel >= 245,
              fCard.whiteLevel);
        check("T20 白卡黑位被暗角占住（黑路不误触发）",
              fCard.blackLevel > 30.0 && fCard.blackLevel < 150.0, fCard.blackLevel);
        check("T20 白卡主体中位数暴露发闷（195~235）",
              fCard.medianLevel >= 195.0 && fCard.medianLevel < 235.0, fCard.medianLevel);
        // 健康白卡：中位数 ≥235 → 卡路不触发
        check("T20 健康白卡中位数够白（≥235）", analyze(makeHealthyCard()).medianLevel >= 235.0,
              analyze(makeHealthyCard()).medianLevel);
        // 黑边剔除回归：发闷内容 + 上下纯黑边 → 黑位不得被黑边拉成 0
        QImage barred = makeHazyCard().copy(0, 0, kW, kH);
        QImage bar(kW, 12, QImage::Format_RGB888);
        bar.fill(qRgb(0, 0, 0));
        QPainter pt(&barred);
        pt.drawImage(0, 0, bar);
        pt.drawImage(0, kH - 12, bar);
        pt.end();
        const auto fBar = analyze(barred);
        check("T20 letterbox 剔除：黑位不被黑边污染（≥30）", fBar.blackLevel >= 30.0,
              fBar.blackLevel);
        check("T20 letterbox 剔除：中位数读数不变（±4）",
              std::abs(fBar.medianLevel - fCard.medianLevel) <= 4.0, fBar.medianLevel);
    }

    // ================= T21 发雾决策：褪色白卡提局部对比 / 褪色彩色场景补 vivid =================
    {
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, makeHazyCard(), 60, 100000);
        check("T21 褪色白卡：tone(CLAHE) 启动（雾里小对比拉开）",
              locked.tone.on && locked.tone.strength >= 28 && locked.tone.strength <= 45,
              locked.tone.strength);
        check("T21 褪色白卡：灰阶内容不发雾 vivid", !locked.vivid.on || locked.vivid.strength == 0,
              locked.vivid.strength);

        EnhanceAgent agent2;
        VideoFx::Options locked2;
        agent2.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked2 = p;
        });
        feed(agent2, makeWashedColorful(), 60, 100000);
        check("T21 褪色彩色场景：vivid 补饱和/压灰黑（≥20）",
              locked2.vivid.on && locked2.vivid.strength >= 20, locked2.vivid.strength);
        check("T21 褪色彩色场景：tone 同步启动（≥40）",
              locked2.tone.on && locked2.tone.strength >= 40, locked2.tone.strength);
    }

    // ================= T22 锐化门采样率归一：低分辨率软画面不再漏锐化 =================
    {
        // 轻度模糊纹理帧：Laplacian 方差落在 (120,240)——旧门(120)判"清晰"不锐化，
        // 新低分辨率门(×2=240，sampleRatio≈1 近原生采样)判"偏软"启动锐化。
        // 两轮 /2 缩放模糊（一轮剩 955）；feed 120 帧：目标偏差过大时可能走衰减重评
        QImage soft = makeBwTextured()
                          .scaled(kW / 2, kH / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .scaled(kW, kH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .scaled(kW / 2, kH / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .scaled(kW, kH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .scaled(kW * 2 / 3, kH * 2 / 3, Qt::IgnoreAspectRatio,
                                  Qt::SmoothTransformation)
                          .scaled(kW, kH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const auto fSoft = analyze(soft);
        check("T22 前置：软帧方差落在 (120,240)", fSoft.sharpness > 120.0 && fSoft.sharpness < 240.0,
              fSoft.sharpness);
        check("T22 前置：近原生采样 sampleRatio≈1", fSoft.sampleRatio > 0.99, fSoft.sampleRatio);
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, soft, 120, 100000);
        check("T22 低分辨率软帧启动锐化", locked.sharpen.on && locked.sharpen.strength > 0,
              locked.sharpen.strength);
        // 高分辨率源（4× 分析降采样）采样率 ≈0.25 → 不属于低分辨率档（门不翻倍）
        QImage big = soft.scaled(kW * 4, kH * 4, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        check("T22 高分辨率源 sampleRatio≈0.25", analyze(big).sampleRatio < 0.3,
              analyze(big).sampleRatio);
    }

    // ================= T23 评分盲区修复：发雾扣分 + 浅底过曝豁免 =================
    {
        // (a) 黑路发雾扣分：同特征仅差黑位，干净帧必须更高
        FrameAnalysis::FrameFeatures fClean;
        fClean.contentBright = 120;
        fClean.contentContrast = 55;
        fClean.sharpness = 300;
        fClean.saturation = 0.3;
        fClean.noise = 0;
        fClean.overexposureRatio = 0.0;
        fClean.blackLevel = 15;
        fClean.whiteLevel = 252;
        fClean.medianLevel = 110;
        FrameAnalysis::FrameFeatures fHazy = fClean;
        fHazy.blackLevel = 80; // 黑路：haze=(80−40)/110≈0.36 → 扣 ~4.4
        const double sClean = compositeScore(fClean);
        const double sHazy = compositeScore(fHazy);
        check("T23 黑路发雾帧扣分（干净帧高 ≥3 分）", sClean - sHazy >= 3.0, sClean - sHazy);

        // (b) 白路发雾：白位 200（乳白）haze≈0.83；健康白位不触发
        FrameAnalysis::FrameFeatures fMilky = fClean;
        fMilky.whiteLevel = 200;
        check("T23 白路 hazeLevel≈0.83", hazeLevel(fMilky) > 0.7 && hazeLevel(fMilky) <= 0.85,
              hazeLevel(fMilky));
        check("T23 健康白位不触发 haze", hazeLevel(fClean) == 0.0, hazeLevel(fClean));

        // (c) 浅底主导帧的过曝豁免：同 20% 高 L 占比，白卡主体（median 220）不扣，
        //     普通场景（median 110）照扣 → 分差 ≥15；整屏纯白仍罚（无信息不得美化）
        FrameAnalysis::FrameFeatures fCardBright = fClean;
        fCardBright.overexposureRatio = 0.20;
        fCardBright.medianLevel = 220;
        fCardBright.whiteLevel = 240; // 避开卡路（<245），隔离过曝门控变量
        FrameAnalysis::FrameFeatures fSceneBlown = fClean;
        fSceneBlown.overexposureRatio = 0.20;
        fSceneBlown.medianLevel = 110;
        const double dOver = compositeScore(fCardBright) - compositeScore(fSceneBlown);
        check("T23 浅底帧过曝豁免（分差 ≥15）", dOver >= 15.0, dOver);
        FrameAnalysis::FrameFeatures fAllWhite = fCardBright;
        fAllWhite.medianLevel = 255;
        const double dWhite = compositeScore(fCardBright) - compositeScore(fAllWhite);
        check("T23 整屏纯白仍罚过曝（分差 ≥15）", dWhite >= 15.0, dWhite);

        // (d) 端到端回归：褪色白卡经 Agent 锁定参数增强后，综合分不得再低于原图
        //     （修复前实测 −3.9：提亮把白场推过 250、反吃过曝惩罚，Agent 自检误判变差）
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, makeHazyCard(), 60, 100000);
        check("T23 前置：褪色白卡已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        const QImage enhanced = VideoFx::apply(makeHazyCard(), locked);
        const double sRaw = compositeScore(analyze(makeHazyCard()));
        const double sEnh = compositeScore(analyze(enhanced));
        check("T23 褪色白卡增强后评分不再倒退（增强 ≥ 原图−1）", sEnh >= sRaw - 1.0, sEnh - sRaw);
    }

    // ================= T24 退化检测方向性：模糊/块效应/色偏（2026-11-06） =================
    {
        // 模糊度载体用"白底+黑字"（真实课件边缘，em 实测 255→110→65 可分）——
        // 高对比硬边棋盘会饱和在 255 附近，轻度模糊后仍偏高，测不出方向性
        QImage text(kW, kH, QImage::Format_RGB888);
        text.fill(qRgb(245, 245, 245));
        for (int y = 16; y < kH - 60; y += 16)
            for (int x = 20; x < kW - 40; x += 3)
                text.setPixel(x, y, qRgb(30, 30, 30));
        QImage textBlur = text.scaled(kW / 2, kH / 2, Qt::IgnoreAspectRatio,
                                      Qt::SmoothTransformation)
                              .scaled(kW, kH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const auto fTextSharp = analyze(text);
        const auto fTextBlur = analyze(textBlur);
        check("T24 模糊帧 blur 显著高于清晰帧（Δ≥0.15）",
              fTextBlur.blur > fTextSharp.blur + 0.15, fTextBlur.blur - fTextSharp.blur);
        check("T24 清晰文字帧 blur 处于低位（<0.3）", fTextSharp.blur < 0.3, fTextSharp.blur);

        // 块效应：8px 棋盘（双轴同时周期对齐=合成块效应）必须高；
        // PPT 文字行（只有行方向周期）双轴取 min 后必须归零——防课件页被误开降噪
        QImage smoothGrad(kW, kH, QImage::Format_RGB888);
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x) {
                const int v = 60 + x * 120 / kW;
                smoothGrad.setPixel(x, y, qRgb(v, v, v));
            }
        const auto fChecker = analyze(makeBwTextured());
        const auto fGrad = analyze(smoothGrad);
        check("T24 周期纹理块效应高于平滑渐变（Δ≥0.1）",
              fChecker.blockiness > fGrad.blockiness + 0.1,
              fChecker.blockiness - fGrad.blockiness);
        check("T24 文字行不误报块效应（双轴取 min，<0.3）", fTextSharp.blockiness < 0.3,
              fTextSharp.blockiness);

        // 色偏：中性灰 vs 偏暖灰——偏色的 cast 必须显著更高
        QImage tinted(kW, kH, QImage::Format_RGB888);
        tinted.fill(qRgb(150, 140, 110)); // 偏黄（红+绿高、蓝低）
        const auto fTint = analyze(tinted);
        const auto fNeutral = analyze(makeFlatGray());
        check("T24 偏色帧 cast 显著高于中性灰（Δ≥0.15）",
              fTint.colorCast > fNeutral.colorCast + 0.15,
              fTint.colorCast - fNeutral.colorCast);
    }

    // ================= T25 锐化守卫反转：降噪启用时高噪画面仍锐化（2026-11-06） =================
    {
        // 暗+噪+糊：旧决策输入噪>5 → 锐化恒 0（与"先降噪后锐化"链序自相矛盾）；
        // 新逻辑本帧降噪启用 → 放行锐化（模糊度/锐度证据链生效）
        EnhanceAgent agent;
        VideoFx::Options locked;
        agent.setStateCallback([&](int st, const VideoFx::Options &p, const QString &) {
            if (st == EnhanceAgent::Locked)
                locked = p;
        });
        feed(agent, makeDarkNoisyBlurry(), 120, 100000);
        check("T25 前置：已锁定", agent.state() == EnhanceAgent::Locked, agent.state());
        check("T25 高噪+降噪启用时锐化放行", locked.sharpen.on && locked.sharpen.strength > 0,
              locked.sharpen.strength);
    }

    std::printf(g_fail ? "\n%d 项失败\n" : "\n全部通过\n", g_fail);
    return g_fail ? 1 : 0;
}
