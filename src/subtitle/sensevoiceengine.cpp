#include "sensevoiceengine.h"

#include "asrhelpers.h"
#include "devroot.h"
#include "mediautils.h"
#include "logger.h"
#include "processregistry.h"
#include "settingsdialog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>
#include <QTemporaryFile>
#include <QThread>

#include <algorithm>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

// ===== SenseVoiceEngine 实现 =====
// 流程：整片音频缓存(AsrHelpers) → 按窗口切片 → sherpa-onnx-offline 一次性识别窗口
// → 解析 JSON(tokens+timestamps) → 按"时间间隙+句长"把 token 流切成字幕条
// → 逐条 onCue 回传(绝对时间)。识别约 30 倍实时，窗口内几秒即出全部条目。

namespace {

// 定位 sherpa-onnx-offline 与模型文件：设置 asr/model、asr/tokens 优先；asr/cli 为高级注册表键（默认空=tools/sherpa 自动发现）
struct SenseVoicePaths
{
    QString cli;
    QString model;
    QString tokens;
};

SenseVoicePaths locateSenseVoice()
{
    SenseVoicePaths p;
    QSettings s;
    p.cli = s.value(QStringLiteral("asr/cli")).toString().trimmed();
    p.model = s.value(QStringLiteral("asr/model")).toString().trimmed();
    p.tokens = s.value(QStringLiteral("asr/tokens")).toString().trimmed();

    // exe 旁（绿色打包布局）优先，其次开发目录相对路径（build 目录上两级）
    // Linux 包布局：运行时二进制在 tools/sherpa/bin（官方 Linux 包结构）
    QStringList dirs{
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("tools/sherpa")),
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("tools/sherpa/bin")),
#ifdef Q_OS_WIN
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("tools/sherpa/"
                                             "sherpa-onnx-v1.13.7-win-x64-shared-MD-"
                                             "Release-no-tts/bin")),
#endif
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("../../tools/sherpa")),
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("../../tools/sherpa/"
                                             "sherpa-onnx-v1.13.7-win-x64-shared-MD-"
                                             "Release-no-tts/bin")),
        QStringLiteral("tools/sherpa")};
    // 兜底：源码树（编译期注入，见 devroot.h）——exe 误落任何构建目录也能找到
    const QString devSherpa = DevRoot::candidate(QStringLiteral("tools/sherpa"));
    if (!devSherpa.isEmpty()) {
        dirs << devSherpa
             << QDir(devSherpa).absoluteFilePath(QStringLiteral(
                     "sherpa-onnx-v1.13.7-win-x64-shared-MD-Release-no-tts/bin"));
    }
    // 二进制名按平台区分（Windows 带 .exe，Linux 无扩展名）
#ifdef Q_OS_WIN
    const QString cliName = QStringLiteral("sherpa-onnx-offline.exe");
#else
    const QString cliName = QStringLiteral("sherpa-onnx-offline");
#endif
    for (const QString &dir : dirs) {
        const QDir d(dir);
        if (p.cli.isEmpty()) {
            const QString cand = d.absoluteFilePath(cliName);
            if (QFileInfo::exists(cand))
                p.cli = cand;
        }
        if (p.model.isEmpty()) {
            const QString cand = d.absoluteFilePath(QStringLiteral("model.int8.onnx"));
            if (QFileInfo::exists(cand))
                p.model = cand;
        }
        if (p.tokens.isEmpty()) {
            const QString cand = d.absoluteFilePath(QStringLiteral("tokens.txt"));
            if (QFileInfo::exists(cand))
                p.tokens = cand;
        }
        if (!p.cli.isEmpty() && !p.model.isEmpty() && !p.tokens.isEmpty())
            break;
    }
    return p;
}

struct TokenItem
{
    QString text;
    double startSec = 0;
};

// 模型事件标签是否为"背景音乐"。SenseVoice 对整段音频打一个事件标签（实测在本版导出里
// 位于 JSON 顶层 event 字段，非 token 流内联）：event=<|BGM|> 即模型自己听出这是配乐，
// 该窗任何文本都是幻觉，整体丢弃——语义级判定，比 silencedetect 音量门限可靠。
// 注意 <|Sing|>(唱歌)不算：歌词转写是内容本质（音乐视频短字幕条为已确认的正确行为）。
bool isBgmEventTag(const QString &eventTag)
{
    return eventTag == QStringLiteral("<|BGM|>");
}

// 把 token 流切成字幕条：遇 0.8s 以上停顿、满 18 字后遇 0.4s 中停顿、28 字硬上限，
// 或单条超 10s 强制断句。无标点输出也能得到自然的字幕节奏。
QVector<Subtitle::Cue> tokensToCues(const QVector<TokenItem> &tokens, qint64 startMs,
                                    qint64 windowMs)
{
    QVector<Subtitle::Cue> cues;
    if (tokens.isEmpty())
        return cues;
    // 时间戳防护：sherpa 对异常音频（强噪声/超短窗）可能输出乱序/负值时间戳——
    // 回跳的 gap 为负会永不断句直到 28 字硬切，且条目 start 取回跳值会产出
    // end<start 的无效 cue（叠加层永不命中、边界合并判定连锁失效）。
    // 先丢弃负值、其余按时间稳定排序再断句
    QVector<TokenItem> items;
    items.reserve(tokens.size());
    for (const TokenItem &t : tokens)
        if (t.startSec >= 0.0)
            items << t;
    std::stable_sort(items.begin(), items.end(),
                     [](const TokenItem &a, const TokenItem &b) {
                         return a.startSec < b.startSec;
                     });
    if (items.isEmpty()) {
        // 时间戳全无效（解析异常）：整窗合成一条保住文本，时间取窗口起点短挂
        Subtitle::Cue c;
        for (const TokenItem &t : tokens)
            c.text += t.text;
        if (!c.text.trimmed().isEmpty()) {
            c.start = startMs;
            c.end = startMs + (windowMs > 0 ? qMin<qint64>(5000, windowMs) : 5000);
            cues << c;
        }
        return cues;
    }
    Subtitle::Cue cur;
    int charCount = 0;
    double lastStart = -10;
    // 拉丁文（英/德/法等）主导判定（lambda 内联：asr_tokens 自测按函数抽取本函数，
    // 须自包含）：非 CJK 字母占可见字符 ≥60% 且 ≥4 个（防 "AI"/纯数字误判）
    auto latinDominant = [](const QString &text) {
        int latin = 0, vis = 0;
        for (const QChar c : text) {
            if (c.isSpace())
                continue;
            ++vis;
            if (c.isLetter() && c.unicode() < 0x2E80)
                ++latin;
        }
        return latin >= 4 && latin * 5 >= vis * 3;
    };
    // ASCII 词字符（字母/数字）——供碎条合并时的拉丁词界空格
    auto wordChar = [](const QChar c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
               || (c >= '0' && c <= '9');
    };
    auto flush = [&](double nextStartSec) {
        if (cur.text.isEmpty())
            return;
        // 条目首尾修整（首 token 的词首空格、尾 token 可能的尾空格）；内部空格
        // 是英文分词信息，保留
        cur.text = cur.text.trimmed();
        if (cur.text.isEmpty())
            return;
        // 条目结束 = 末 token 之后留读秒（可读性保留），长句按字数多留一拍
        // （28 字 ≈ 1.9s）；下一句紧随则无缝衔接。关键：绝不能跨过大段静音把
        // 结束时间拖到下一个 token——否则歌声停顿时一条 1~2 字的字幕会挂在
        // 画面上十几秒
        double endSec = lastStart + 0.8 + 0.04 * charCount;
        if (nextStartSec > 0)
            endSec = qMin(endSec, nextStartSec);
        qint64 endMs = startMs + qint64(endSec * 1000);
        if (windowMs > 0)
            endMs = qMin(endMs, startMs + windowMs);
        cur.end = qMax(cur.end, endMs);
        cues << cur;
        cur = Subtitle::Cue{}; // 必须重置，否则后续条目会累积前文
        charCount = 0;
    };
    for (const TokenItem &t : items) {
        const double gap = t.startSec - lastStart;
        // 断句优先级：明显停顿(0.8s) > 满18字后的中停顿(0.4s) > 28字硬上限。
        // 阈值偏宽松——字幕一行更长、节奏更完整，避免碎句。
        // 拉丁文主导的条目按词数断句（软 12 词@0.4s、硬 20 词）：28 个字母 ≈ 5 个单词，
        // 按字数会把英文切成 2~4 词碎句；中文路径阈值完全不变（多语言支持 2026-11-10）
        if (!cur.text.isEmpty()) {
            int words = 0;
            if (latinDominant(cur.text))
                words = cur.text.count(QLatin1Char(' ')) + 1;
            const bool softBreak =
                words > 0 ? (words >= 12 && gap > 0.4) : (charCount >= 18 && gap > 0.4);
            const bool hardBreak = words > 0 ? words >= 20 : charCount >= 28;
            if (gap > 0.8 || softBreak || hardBreak)
                flush(t.startSec);
        }
        if (cur.text.isEmpty()) {
            cur.start = startMs + qint64(t.startSec * 1000);
            cur.end = cur.start;
        }
        // token 原样拼接（词首空格由 runRange 保留，即 sentencepiece 的分词信息，
        // 见该处注释）；flush 时再修整条目首尾
        cur.text += t.text;
        charCount += t.text.size();
        cur.end = startMs + qint64((t.startSec + 0.3) * 1000); // 单 token 时长估计
        lastStart = t.startSec;
        // 无停顿的连续语流：单条超 10s 强制断句
        if (cur.end - cur.start > 10000)
            flush(t.startSec + 0.3);
    }
    flush(-1);
    // 2 字碎条并回前条（如“x一”“y一”因说话停顿单独成条，观感差）；前条以“开放
    // 字”收尾（等/在/和/把…，几乎不会是句子收尾）也并回——两者都要求合并后可见
    // 字数 ≤24，结束时间取较大者（字幕跨停顿多挂一会可接受）
    QVector<Subtitle::Cue> mergedOut;
    mergedOut.reserve(cues.size());
    const auto visLen = [](const QString &s) {
        int n = 0;
        for (const QChar c : s)
            if (!c.isSpace())
                ++n;
        return n;
    };
    for (const Subtitle::Cue &c : cues) {
        // 碎条阈值按文字系统放大：拉丁文 12 可见字符（≈2 短词）算碎条、合并后 ≤70
        // 字符（≈12 词）；中文维持 2 字/24 字原口径（多语言支持 2026-11-10）
        const bool latinC = latinDominant(c.text);
        const int smallThresh = latinC ? 12 : 2;
        const int combThresh = latinC ? 70 : 24;
        if (!mergedOut.isEmpty()
            && (visLen(c.text) <= smallThresh || Subtitle::endsWithOpenClassChar(mergedOut.last().text))
            && visLen(mergedOut.last().text) + visLen(c.text) <= combThresh) {
            // 拼接点两侧都是 ASCII 词字符（如 "…object" + "the center…"，条目切在
            // 词间且各自的词首空格已随 flush 修整掉）→ 补一个词界空格；
            // 中文边界不匹配、原样粘连（asr_tokens 用例锁定 "yc"）
            if (!mergedOut.last().text.isEmpty() && !c.text.isEmpty()
                && wordChar(mergedOut.last().text.back()) && wordChar(c.text.front()))
                mergedOut.last().text += QLatin1Char(' ');
            mergedOut.last().text += c.text;
            mergedOut.last().end = qMax(mergedOut.last().end, c.end);
            continue;
        }
        mergedOut << c;
    }
    return mergedOut;
}

#ifdef Q_OS_WIN
// 取 8.3 短路径。文件须已存在；拿不到时原样返回。注意：**短路径在 CJK 机器上
// 不保证 ASCII**——GBK 系统给纯中文名生成的"短名"形如「中文临~1」（2026-10-17
// 中文 TEMP 实测），所以这只是尽力而为的兜底，主力机制是 CWD+文件名（见
// runRange 注释）。
QString asciiShortPath(const QString &path)
{
    const std::wstring w = QDir::toNativeSeparators(path).toStdWString();
    std::wstring buf(MAX_PATH, L'\0');
    DWORD n = GetShortPathNameW(w.c_str(), buf.data(), MAX_PATH);
    if (n > static_cast<DWORD>(MAX_PATH)) { // 缓冲不足：按返回长度重试一次
        buf.resize(n, L'\0');
        n = GetShortPathNameW(w.c_str(), buf.data(), n);
    }
    if (n == 0)
        return path;
    buf.resize(n);
    return QString::fromStdWString(buf);
}
#else
// 非 Windows：本地文件系统原生 UTF-8，无需转换
QString asciiShortPath(const QString &path) { return path; }
#endif

} // namespace

bool senseVoiceEngineReady(QString *whyNot)
{
    const SenseVoicePaths p = locateSenseVoice();
    if (p.cli.isEmpty() || p.model.isEmpty() || p.tokens.isEmpty()) {
        if (whyNot) {
            if (p.cli.isEmpty())
                *whyNot = QStringLiteral("未找到 sherpa-onnx-offline 可执行程序");
            else if (p.model.isEmpty())
                *whyNot = QStringLiteral("未找到 SenseVoice 模型(model.int8.onnx)");
            else
                *whyNot = QStringLiteral("未找到 SenseVoice 词表(tokens.txt)");
        }
        return false;
    }
    return true;
}

void senseVoiceSweepStaleSlices()
{
    // 模型目录是切片的优先落点（与模型同目录才能以"CWD+文件名"传参）：目录可写时
    // 窗口切片写在这里。临时切片正常生命周期是秒~分钟，超 6h = 属主已崩溃/断电，
    // 一并清扫（与 AsrHelpers::cleanupStaleTempArtifacts 的临时目录清扫配套）。
    const SenseVoicePaths p = locateSenseVoice();
    if (p.model.isEmpty())
        return;
    const QDir modelDir = QFileInfo(p.model).dir();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    int removed = 0;
    const auto slices = modelDir.entryInfoList(
        QStringList{QStringLiteral("ssv_asr_slice_*.wav")}, QDir::Files);
    for (const QFileInfo &fi : slices) {
        if (now - fi.lastModified().toMSecsSinceEpoch() > 6 * 3600 * 1000LL
            && QFile::remove(fi.absoluteFilePath()))
            ++removed;
    }
    if (removed > 0)
        Logger::instance().info(QStringLiteral("SenseVoice：清理模型目录遗留切片 %1 个")
                                    .arg(removed));
}

QVector<Subtitle::Cue> SenseVoiceEngine::run(const QString &mediaPath, qint64 durationMs,
                                             const ProgressFn &progress, const CueFn &onCue)
{
    if (durationMs <= 0)
        return runRange(mediaPath, 0, durationMs, progress, onCue);
    // 整片按窗滚动识别。批量窗取 120s（2026-11-10 提速定案）：窗越大 sherpa 冷启越少
    // （1h 视频 80→30 次，识别 ≈5.5→4min）；实测 >180s 整段会 fail-fast 崩溃
    // （exit=0xC0000409，长序列注意力激活内存失控），120s 在安全裕量内。
    // 实时链路仍走 runRange 45s 窗（锚定播放头），不受本常量影响。逐窗上报进度、
    // 逐条 onCue 流式回传。整片一次调用的旧做法：任务行进度冻结数分钟、长视频整片
    // wav 常驻内存（3h ≈ 350MB）、取消只能在整片调用结束后生效，且长片必崩。
    constexpr qint64 kBatchWindowMs = 120000;
    constexpr qint64 kFallbackWindowMs = 45000;
    QVector<Subtitle::Cue> all;
    all.reserve(int(durationMs / 3000) + 16); // 经验值：约 3s 一条
    qint64 cursor = 0;
    while (cursor < durationMs) {
        if (m_cancel.load())
            return {}; // 取消：丢弃全部进度（与旧语义一致，由调用方判 cancelRequested）
        const qint64 len = qMin(kBatchWindowMs, durationMs - cursor);
        QVector<Subtitle::Cue> part = runRange(mediaPath, cursor, len, nullptr, onCue);
        if (m_cancel.load())
            return {};
        // 空大窗兜底：SenseVoice 对整窗打一个事件标签，窗内含配乐(<|BGM|>)时整窗
        // 丢弃——窗越大"误伤"半径越大（片头 OP 音乐 + 讲话混在同一窗会被整窗吞掉，
        // 复现"视频开头无字幕"旧症）。凡空窗回退为 45s 子窗重试：BGM 只污染其所在
        // 子窗，人声子窗正常出字；纯静音空窗多花几次冷启（罕见，代价可忽略）。
        if (part.isEmpty() && len > kFallbackWindowMs) {
            for (qint64 off = 0; off < len; off += kFallbackWindowMs) {
                if (m_cancel.load())
                    return {};
                const qint64 subLen = qMin(kFallbackWindowMs, len - off);
                QVector<Subtitle::Cue> sub =
                    runRange(mediaPath, cursor + off, subLen, nullptr, onCue);
                if (m_cancel.load())
                    return {};
                // 子窗边界劈句去重，与主循环同口径
                if (!sub.isEmpty() && !part.isEmpty()) {
                    const auto merged = Subtitle::mergeBoundaryCues(part.last(), sub.first());
                    if (merged) {
                        part.last() = *merged;
                        sub.removeFirst();
                    }
                }
                part += sub;
            }
        }
        // 窗口边界劈句去重（与实时链路同口径）：前窗 +2s 尾部语境已完整转写跨界句，
        // 本窗从句中起切会把重叠段再转写一遍
        if (!part.isEmpty() && !all.isEmpty()) {
            const auto merged = Subtitle::mergeBoundaryCues(all.last(), part.first());
            if (merged) {
                all.last() = *merged;
                part.removeFirst();
            }
        }
        all += part;
        cursor += len;
        // 识别阶段映射到 20~100%（切片/准备约占前段）
        if (progress)
            progress(qBound(20, int(cursor * 80 / durationMs) + 20, 100),
                     QStringLiteral("语音识别"));
    }
    return all;
}

QVector<Subtitle::Cue> SenseVoiceEngine::runRange(const QString &mediaPath, qint64 startMs,
                                                  qint64 durationMs, const ProgressFn &progress,
                                                  const CueFn &onCue)
{
    // 注意：这里绝不能重置 m_cancel——run() 的分块循环逐窗调用本函数，入口重置会
    // 抹掉窗间落下的取消请求。两个调用方（实时控制器每窗新引擎 resetCancel /
    // 批量任务新建引擎）都自行负责初始态。
    if (durationMs <= 0)
        return {};
    auto report = [&progress](int pct, const QString &step) {
        if (progress)
            progress(qBound(0, pct, 100), step);
    };
    report(5, QStringLiteral("准备音频"));

    // ---- 0) 引擎定位提前：切片要落进模型目录（下方"sherpa 参数路径"注释说明原因）
    const SenseVoicePaths p = locateSenseVoice();
    if (p.cli.isEmpty() || p.model.isEmpty() || p.tokens.isEmpty()) {
        Logger::instance().warn(QStringLiteral(
            "SenseVoice: 引擎文件不全(cli=%1 model=%2 tokens=%3)")
                                    .arg(p.cli, p.model, p.tokens));
        return {};
    }
    const QDir modelDir = QFileInfo(p.model).dir();
    // 切片落点 = 模型目录（与模型/词表同目录才能以"CWD+文件名"传参）。模型目录
    // 可能只读（Program Files 安装）：写入探测失败退回系统临时目录，此时仅当
    // %TEMP% 全路径含非 ASCII（中文用户名）才会触发 sherpa 的路径缺陷，日志可见。
    QDir sliceDir = modelDir;
    {
        QTemporaryFile probe(modelDir.filePath(QStringLiteral("ssv_probe_XXXXXX")));
        if (!probe.open())
            sliceDir.setPath(QDir::tempPath());
    }

    // ---- 1) 有缓存用缓存(流复制)，没缓存直接从媒体切窗口 ----
    // 切片多带 2s 尾部语境：让跨窗句子在下一窗起点前自然收尾，字幕结束才能跟音对齐
    const QString ff = MediaUtils::findFfmpeg();
    if (ff.isEmpty())
        Logger::instance().warn(QStringLiteral("SenseVoice: 未找到 ffmpeg，无法切音频"));
    QString wav;
    bool ok = false;
    // 覆盖校验：缓存实际时长必须盖住窗口末端+2s 尾部语境（此前把 45s 窗口长当
    // 全片时长传进来，阈值掉到 ~1.3MB，半截缓存永久漏检 → 字幕静默丢失）
    const QString cached =
        AsrHelpers::cachedWavPathIfReady(mediaPath, startMs + durationMs + 2000);
    if (!cached.isEmpty())
        wav = AsrHelpers::sliceWindow(cached, startMs, durationMs + 2000, ff, true, &ok,
                                      sliceDir.path());
    if (wav.isEmpty() && !ff.isEmpty())
        wav = AsrHelpers::sliceWindow(mediaPath, startMs, durationMs + 2000, ff, false, &ok,
                                      sliceDir.path());
    if (wav.isEmpty()) {
        Logger::instance().warn(QStringLiteral("SenseVoice: 音频切片失败(缓存/媒体均未成功)"));
        return {};
    }
    // 切片用完即删（RAII 兜底）：BGM 事件门/无结果 JSON 等早退路径也绝不能泄漏
    // 临时切片——此前这些路径不删，每个失败窗口向模型目录/临时目录漏 ~1.4MB
    struct SliceCleanup {
        QString path;
        ~SliceCleanup() { QFile::remove(path); }
    } sliceGuard{wav};
    report(20, QStringLiteral("语音识别"));
    // 线程数压到一半(≤6)：识别与视频解码共存，避免抢占解码导致丢帧
    const int threads = qBound(2, QThread::idealThreadCount() / 2, 6);
    // 语言由设置→引擎页选择；auto=传空值，SenseVoice 按音频自动检测(zh/en/ja/ko/yue)，
    // 硬编码单一语言时外语视频出不了字幕
    const QString asrLang = AppSettings::asrLanguage();
    const QString langFlag = QStringLiteral("--sense-voice-language=")
                             + (asrLang == QStringLiteral("auto") ? QString() : asrLang);
    // sherpa-onnx 的 Windows 构建命令行通路是非 Unicode 安全的（窄字符 argv 直接
    // fopen，不做宽字符转换）：模型/词表/wav 任一参数路径含非 ASCII（安装目录
    // 「知映-portable」、中文用户名的 %TEMP% 等）必报 "xxx does not exist /
    // Errors in config!" 退出 -1，QProcess 侧只剩 exit=-1 无因可查（2026-10-16
    // 新机字幕不能生成的根因）。唯一可靠的规避 = **CWD + 纯 ASCII 文件名**：
    // 相对名由进程按宽字符 CWD 解析，与系统代码页无关。注意 8.3 短路径在 CJK
    // 机器上不可用——GBK 系统给纯中文名生成的"短名"就是「中文临~1」这种含中文
    // 形式（2026-10-17 中文 TEMP 实测），并非 ASCII。
    //   模型/词表 → 工作目录切到其所在目录，传文件名（定位器文件名固定 ASCII；
    //   词表与模型不在同目录时退回短路径，仅英文代码页机器能救）；
    //   wav → 切片直接写进模型目录（见上方 sliceDir），传文件名；模型目录只读
    //   时退回 %TEMP% + 短路径（仅 %TEMP% 全路径 ASCII 时有效）。
    // exe 仍用绝对路径启动：其依赖 DLL（onnxruntime 等）按 exe 自身目录解析，
    // 与工作目录无关。
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    const bool tokensBeside = QFileInfo(p.tokens).dir() == modelDir;
    const bool wavBeside = QFileInfo(wav).dir() == modelDir;
    proc.setWorkingDirectory(modelDir.path());
    proc.start(p.cli, {QStringLiteral("--sense-voice-model=")
                           + (tokensBeside ? QFileInfo(p.model).fileName()
                                           : asciiShortPath(p.model)),
                       QStringLiteral("--tokens=")
                           + (tokensBeside ? QFileInfo(p.tokens).fileName()
                                           : asciiShortPath(p.tokens)),
                       langFlag,
                       QStringLiteral("--num-threads=") + QString::number(threads),
                       wavBeside ? QFileInfo(wav).fileName() : asciiShortPath(wav)});
    ProcessRegistry::add(&proc); // 退出时统一补杀外部进程
    if (!proc.waitForStarted(15000)) {
        Logger::instance().warn(QStringLiteral("SenseVoice: 无法启动 %1").arg(p.cli));
        return {};
    }
    QByteArray out;
    while (proc.state() == QProcess::Running) {
        if (m_cancel.load()) {
            proc.kill();
            proc.waitForFinished(3000);
            return {};
        }
        if (proc.waitForReadyRead(200))
            out += proc.readAllStandardOutput();
    }
    proc.waitForFinished(-1);
    out += proc.readAllStandardOutput();
    if (proc.exitCode() != 0) {
        // sherpa 的 stderr 混在合并流里，此前失败路径直接丢弃 → exit=-1 无因可查
        //（2026-10-16 新机「字幕不能生成」的定位正是靠手工复刻才拿到那行 stderr）
        const QString tail =
            QString::fromUtf8(out.right(400)).simplified().left(300);
        Logger::instance().warn(QStringLiteral("SenseVoice: 识别失败 exit=%1%2")
                                    .arg(proc.exitCode())
                                    .arg(tail.isEmpty() ? QString()
                                                        : QStringLiteral("：%1").arg(tail)));
        return {};
    }

    // ---- 3) 解析 JSON 行：取含 "text" 且含 "timestamps" 的最后一行 ----
    QJsonDocument doc;
    const QList<QByteArray> lines = out.split('\n');
    for (int i = lines.size() - 1; i >= 0; --i) {
        const QByteArray t = lines.at(i).trimmed();
        if (t.startsWith('{') && t.contains("\"timestamps\"")) {
            doc = QJsonDocument::fromJson(t);
            break;
        }
    }
    if (doc.isNull()) {
        // 带上原始输出首尾：无 JSON 的因可能藏在 stderr 混流里（截断/进程异常/版本差异）
        const QString head = QString::fromUtf8(out.left(200)).simplified();
        const QString tail = QString::fromUtf8(out.right(400)).simplified();
        Logger::instance().warn(QStringLiteral(
            "SenseVoice: 输出中无结果 JSON（exit=0，out=%1B）首:%2 尾:%3")
                                    .arg(out.size())
                                    .arg(head, tail));
        return {};
    }
    const QJsonObject obj = doc.object();
    const QJsonArray tokens = obj.value(QStringLiteral("tokens")).toArray();
    const QJsonArray stamps = obj.value(QStringLiteral("timestamps")).toArray();

    // ---- 2.5) 模型级事件门：整窗被标为背景音乐则任何 token 都是幻觉，整体丢弃。
    //      实测纯音乐 event=<|BGM|> 时 tokens 本就为空（模型自己抑制了转写）；
    //      此门兜住"标了 BGM 却仍吐 token"的情况，并在日志里把"音乐窗"与"无人声窗"区分开
    if (isBgmEventTag(obj.value(QStringLiteral("event")).toString())) {
        Logger::instance().info(
            QStringLiteral("SenseVoice: 模型判定窗口为背景音乐，丢弃(%1s~%2s, %3 个token)")
                .arg(startMs / 1000)
                .arg((startMs + durationMs) / 1000)
                .arg(tokens.size()));
        return {};
    }

    QVector<TokenItem> items;
    items.reserve(stamps.size());
    for (int i = 0; i < stamps.size() && i < tokens.size(); ++i) {
        TokenItem it;
        it.text = tokens.at(i).toString();
        it.startSec = stamps.at(i).toDouble();
        // 过滤 <|zh|> 等特殊标记与空 token
        if (it.text.trimmed().isEmpty() || it.text.startsWith(QStringLiteral("<|")))
            continue;
        // 词首空格必须保留（2026-11-10 修英文粘连）：SenseVoice 的英文 token 用前导
        // 空格标记词起点，子词片（"we","l","com","e" 同属 "welcome"）不带空格——
        // 原样拼接即得正确词界。此前 .trimmed() 抹掉空格 → 整段粘成
        // "welcometoday'sphysics…"。防中文杂散空格：首非空字符不是拉丁词字符的
        // token（中文字/中文标点）仍按旧口径 trim
        static const QRegularExpression kLatinLead(QStringLiteral("^\\s*[A-Za-z0-9]"));
        if (!kLatinLead.match(it.text).hasMatch())
            it.text = it.text.trimmed();
        items << it;
    }

    // ---- 3) 人声区间过滤：片头曲/间奏里的纯配乐会诱导幻觉 token，剔除之 ----
    // 门限为设置「人声判定灵敏度」三档（-40 保留弱人声 / -30 标准 / -20 强过滤）
    const auto spans =
        AsrHelpers::speechSpansOfAudio(wav, ff, AppSettings::asrSpeechGateDb());
    if (!spans.isEmpty()) {
        QVector<TokenItem> voiced;
        voiced.reserve(items.size());
        for (const TokenItem &t : items) {
            for (const auto &sp : spans) {
                // 容忍 0.4s 边界误差
                if (t.startSec >= sp.first - 0.4 && t.startSec <= sp.second + 0.4) {
                    voiced << t;
                    break;
                }
            }
        }
        if (voiced.isEmpty()) {
            Logger::instance().info(QStringLiteral("SenseVoice: 本窗口无人声，跳过(%1s~%2s)")
                                        .arg(startMs / 1000)
                                        .arg((startMs + durationMs) / 1000));
            return {};
        }
        items = voiced;
    }

    report(90, QStringLiteral("整理字幕"));
    // 尾部多带的 2s 语境允许句尾自然延伸，但条目起点仍须落在本窗口内
    const QVector<Subtitle::Cue> windowCues =
        tokensToCues(items, startMs, durationMs + 2000);
    QVector<Subtitle::Cue> cues;
    for (const Subtitle::Cue &c : windowCues) {
        if (c.start < startMs + durationMs)
            cues << c;
    }
    report(100, QStringLiteral("语音识别完成"));
    if (onCue)
        for (const Subtitle::Cue &c : cues)
            onCue(c); // 逐条回传，供实时叠加
    return cues;
}
