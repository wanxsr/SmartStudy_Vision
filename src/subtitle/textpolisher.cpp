#include "textpolisher.h"

#include "llamaserver.h"
#include "llmutils.h"
#include "logger.h"
#include "settingsdialog.h"
#include "subtitlestore.h"

#include <QApplication>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSemaphore>
#include <QThread>
#include <QtConcurrent>
#include <algorithm>
#include <memory>

// ===== TextPolisher 实现 =====
// 每批字幕(一块)的校对 = 一次本地 LLM 单轮调用：提示词要求"只纠错不改写、行号一一对应"，
// 低温度(0.1)抑制发挥；输出按行号解析并与原文逐行对齐，行数不匹配则整批丢弃保留原文。
// 校对在 QtConcurrent 工作线程执行，同一时刻最多一个作业，作业按序排队。
// 推理通道两级：常驻 llama-server（HTTP，模型只加载一次，块间省 ~10s）优先；
// 服务不可用/启动失败 → 回退 llama-cli 进程路径（旧行为，冷启动但零依赖）。
// HTTP 请求在工作线程发起、经 invokeMethod 转到 GUI 线程执行（QNetworkAccessManager
// 线程约束），worker 用信号量阻塞等结果——与旧的 QProcess 轮询等待同构。

namespace {

// 校对提示词：只改确凿同音错/错别字，宁缺毋滥；行号一一对应，禁止括号注释、禁止改写增删。
// 实测小模型(1.5b)会"很有把握地"乱猜或加词，必须用"不猜不改"强约束 + finishJob 的编辑距离护栏兜底。
QString buildPrompt(const QVector<Subtitle::Cue> &cues)
{
    QString text = QStringLiteral(
        "你是字幕校对员。下面是一段语音识别得到的视频字幕，里面混入了同音字错误和错别字。请逐行校对：\n"
        "规则：\n"
        "1. 只有当你确定某个字明显是错别字、能给出正确写法时才修改；稍有疑虑就原样保留，不猜不改；\n"
        "2. 每行仅修正该行内的文字，可补标点；较长句子请在语义停顿处补逗号/句号（便于字幕分句），"
        "但仍严禁增删字词、改写句式、合并拆分或翻译。例外（去冗余）：可删除不改变句意的口头冗余——"
        "独立的语气词/口癖（嗯、呃、啊、那个、这个、就是说、对吧、是吧）与口误重复（然后然后），"
        "删后必须保持语义完整；指示用法（那个方案）与正常叠词（谢谢、天天）不得删；\n"
        "3. 专有名词、英文、数字保持原样（数学函数名 sine/cosine/tangent 可写成 sin/cos/tan）；"
        "中文数字(一/二/三…)与阿拉伯数字(1/2/3…)不得互相转换；普通叙述里不得引入特殊字符。"
        "格式规范化：全角英数与符号统一改半角（１２３→123、ＡＢＣ→ABC、３km→3km），"
        "省略号与重复标点规范化。"
        "例外（只在明显是公式/化学式/分数/物理量语境时替换，普通叙述里的“第一题/第二种”等保持原样）："
        "化学式与变量下标的数字写成下标（CO2→CO₂、H2O→H₂O、x1→x₁、a2→a₂），"
        "变量/物理量后面的中文数字序号同样视作下标（x一→x₁、y二→y₂）；"
        "幂写成上标（x的平方→x²、10的三次方→10³）；"
        "语音读出的分数改写为分数形式（二分之一→½、三分之二→⅔、四分之三→¾、"
        "七分之二这类没有专用字符的写成 2/7）；"
        "角度读数写成度符号（九十度→90°、四十五度→45°、一百八十度→180°）；"
        "口述的上下标记法直接写成符号（CO下标2→CO₂、x下标1→x₁、10上标3→10³）；\n"
        "4. 数学/物理内容：如果某行明显在读公式或讲解数学记号，把语音读出的符号改成标准写法——"
        "希腊字母名称改符号（阿尔法→α、贝塔→β、伽马→γ、德尔塔→δ、派→π、西格玛→σ、兰姆达/拉姆达→λ、"
        "欧米伽/欧米加→ω、西塔→θ、缪→μ、伊普西龙/艾普西龙→ε、斐/菲→φ、柔→ρ、泽塔→ζ、伊塔→η、"
        "克西→ξ、普西→ψ）；口语运算符改符号（等于→=、不等于→≠、小于等于→≤、大于等于→≥、"
        "乘以→×、除以→÷、正负→±、无穷→∞、根号→√）。只在明显是公式时替换，普通叙述里的"
        "“等于/派/阿尔法”等保持原样；数学符号替换不算增删字词；\n"
        "5. 逐行校对后，只输出需要修改的行（没有问题的行不要输出，这样能大幅提速）："
        "每行格式固定为：行号. 该行修正后的全文；行号必须是输入里的真实行号且按行号"
        "升序排列；每行必须独占一行；哪怕整行只改一个字也要输出整行全文；一行都没错"
        "就什么都不输出；\n"
        "6. 只要输出修改行，禁止括号注释、禁止解释说明。\n\n"
        "文本：\n");
    for (int i = 0; i < cues.size(); ++i)
        text += QStringLiteral("%1. %2\n").arg(i + 1).arg(cues.at(i).text);
    return text;
}

// 修正行与原句的编辑距离护栏：距离超过阈值说明模型可能大面积改写/插入虚构内容，
// 该行不采纳（保留原文）。阈值=2 起（单/双字错更），随长度放宽到原长的 1/3。
int editDistance(const QString &a, const QString &b)
{
    const int n = a.size(), m = b.size();
    if (n == 0)
        return m;
    if (m == 0)
        return n;
    QVector<int> prev(m + 1), cur(m + 1);
    for (int j = 0; j <= m; ++j)
        prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = qMin(qMin(cur[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
        }
        std::swap(prev, cur);
    }
    return prev[m];
}

bool editDistanceWithinLimit(const QString &orig, const QString &corr)
{
    return editDistance(orig, corr) <= qMax(2, orig.size() / 3);
}

// 下标/上标/全角数字字母等"格式字符"：校对不应引入这类字符。
static bool isScriptChar(QChar c)
{
    const ushort u = c.unicode();
    return (u >= 0x2070 && u <= 0x209C)          // 上标 ⁰¹²… 与下标 ₀₁₂… ₐₑ…
           || u == 0x00B2 || u == 0x00B3 || u == 0x00B9 // ² ³ ¹
           || (u >= 0xFF10 && u <= 0xFF19)        // 全角数字 ０-９
           || (u >= 0xFF21 && u <= 0xFF3A)        // 全角大写 Ａ-Ｚ
           || (u >= 0xFF41 && u <= 0xFF5A);       // 全角小写 ａ-ｚ
}

static bool isCjkNumeral(QChar c)
{
    return QStringLiteral("零一二三四五六七八九十百千万两").contains(c);
}

// 数字/格式安全护栏：校对只允许改同音错字，禁止把数字↔中文数字互相转换、
// 或引入下标/上标等格式化字符（1.5B 模型爱把"一"改成"1"、把 CO2 写成 CO₂）。
// 返回 true = 该改动属"格式规范化"而非纠错，应回退保留原文。
bool isFormatNormalization(const QString &orig, const QString &corr)
{
    // 引入了原文没有的格式字符（下标/上标/全角）→ 不安全
    for (const QChar c : corr)
        if (isScriptChar(c) && !orig.contains(c))
            return true;
    // 数字 / 中文数字的数量分布发生变化 → 不安全（一→1、1→一 都拦）
    int od = 0, oc = 0, cd = 0, cc = 0;
    for (const QChar c : orig) {
        if (c.isDigit())
            ++od;
        else if (isCjkNumeral(c))
            ++oc;
    }
    for (const QChar c : corr) {
        if (c.isDigit())
            ++cd;
        else if (isCjkNumeral(c))
            ++cc;
    }
    return od != cd || oc != cc;
}

// 数学符号（希腊字母/运算符）：字幕优化允许把语音读出的"阿尔法/派/等于"改成符号，
// 这类改动会改变字符数、也不是"错别字"，不能套用编辑距离与数字格式护栏。
static bool isMathSymbolChar(QChar c)
{
    const ushort u = c.unicode();
    if (u >= 0x0391 && u <= 0x03C9) // 希腊字母 α-ω / Α-Ω
        return true;
    return QStringLiteral("=≠≤≥×÷±∞√°%∑∫≈→←").contains(c);
}

// 原句里出现"语音读法"的数学词，且修正句引入了原句没有的数学符号 → 判为数学规范化。
// 长度差限制防止模型借机大段改写/加解释；普通叙述中的"等于/派"不会被判进来。
static bool isMathNormalization(const QString &orig, const QString &corr)
{
    static const QStringList spoken = {
        QStringLiteral("阿尔法"), QStringLiteral("贝塔"), QStringLiteral("伽马"),
        QStringLiteral("德尔塔"), QStringLiteral("伊普西"), QStringLiteral("艾普西"),
        QStringLiteral("泽塔"), QStringLiteral("伊塔"), QStringLiteral("西塔"),
        QStringLiteral("兰姆达"), QStringLiteral("拉姆达"), QStringLiteral("缪"),
        QStringLiteral("克西"), QStringLiteral("派"), QStringLiteral("西格玛"),
        QStringLiteral("斐"), QStringLiteral("菲"), QStringLiteral("柔"),
        QStringLiteral("普西"), QStringLiteral("欧米伽"), QStringLiteral("欧米加"),
        QStringLiteral("等于"), QStringLiteral("不等于"), QStringLiteral("小于"),
        QStringLiteral("大于"), QStringLiteral("乘以"), QStringLiteral("除以"),
        QStringLiteral("正负"), QStringLiteral("无穷"), QStringLiteral("根号"),
        QStringLiteral("分之"), QStringLiteral("度"), QStringLiteral("百分"),
        QStringLiteral("sine"), QStringLiteral("cosine"), QStringLiteral("tangent")};
    bool hasSpoken = false;
    for (const QString &w : spoken)
        if (orig.contains(w)) {
            hasSpoken = true;
            break;
        }
    if (!hasSpoken)
        return false;
    bool introduced = false;
    for (const QChar c : corr)
        if (isMathSymbolChar(c) && !orig.contains(c)) {
            introduced = true;
            break;
        }
    if (!introduced)
        return false;
    return qAbs(orig.size() - corr.size()) <= 8;
}

// ---- 下标/上标/分数识别（2026-10-19 用户需求：CO₂、x₁、½ 要在字幕里正确呈现）----

// 数字对应的下标/上标字符；无对应返回空 QChar
static QChar scriptDigit(QChar d, bool sub)
{
    static const QString sup = QStringLiteral("⁰¹²³⁴⁵⁶⁷⁸⁹");
    static const QString subChars = QStringLiteral("₀₁₂₃₄₅₆₇₈₉");
    const int v = d.digitValue();
    if (v < 0)
        return QChar();
    return sub ? subChars.at(v) : sup.at(v);
}

// “纯上下标换写”：corr 与 orig 等长且逐字符相同，唯一差异是数字被换写成同值的
// 上标/下标字符（CO2→CO₂、x2→x²、x1和x2→x₁和x₂）。纯格式变换不动内容，恒安全
// 放行——该不该换写由提示词的“明显公式/化学式语境”约束把关（普通叙述不会触发）
static bool isPureScriptSwap(const QString &orig, const QString &corr)
{
    if (orig.size() != corr.size())
        return false;
    bool any = false;
    for (int i = 0; i < orig.size(); ++i) {
        const QChar o = orig.at(i), c = corr.at(i);
        if (o == c)
            continue;
        // 中文数字序号作变量下标（x一→x₁）：单字一~九换同值上/下标也算纯格式换写
        if (!o.isDigit() && o.unicode() >= 0x4E00) {
            const int v = QStringLiteral("一二三四五六七八九").indexOf(o);
            if (v >= 0
                && (c == scriptDigit(QChar(QLatin1Char('1' + v)), /*sub=*/true)
                    || c == scriptDigit(QChar(QLatin1Char('1' + v)), /*sub=*/false))) {
                any = true;
                continue;
            }
            return false;
        }
        if (!o.isDigit())
            return false;
        if (c != scriptDigit(o, /*sub=*/true) && c != scriptDigit(o, /*sub=*/false))
            return false;
        any = true;
    }
    return any;
}

// 分数换写：corr 引入了分数字符（½⅓⅔…）或 a/b 形式，且 orig 里有“分之”口语读法。
// 分数字形/比值形式不会凭空改变语义，读法在场即放行
static bool isFractionConversion(const QString &orig, const QString &corr)
{
    static const QString fracs = QStringLiteral("½⅓⅔¼¾⅕⅖⅗⅘⅙⅚⅛⅜⅝⅞⅐⅑⅒");
    if (!orig.contains(QStringLiteral("分之")))
        return false;
    bool introduced = false;
    for (const QChar c : corr)
        if (fracs.contains(c) && !orig.contains(c))
            introduced = true;
    static const QRegularExpression ratio(QStringLiteral("\\d+\\s*/\\s*\\d+"));
    if (!introduced && ratio.match(corr).hasMatch() && !ratio.match(orig).hasMatch())
        introduced = true;
    return introduced && qAbs(orig.size() - corr.size()) <= 8;
}

// ---- 格式规范化/去冗余（2026-10-19 用户需求）----

// 全角→半角（FF01–FF5E → ASCII 0x21–0x7E，含全角数字/字母/符号），全角空格→半角。
// 纯字形宽度统一、不改任何内容，确定性执行不依赖模型
static QString applyWidthNormalization(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        const ushort u = c.unicode();
        if (u == 0x3000)
            out += QLatin1Char(' ');
        else if (u >= 0xFF01 && u <= 0xFF5E)
            out += QChar(static_cast<char16_t>(u - 0xFEE0));
        else
            out += c;
    }
    return out;
}

// 去冗余护栏：corr 恰为 orig 删除“口头冗余”后的结果（纯删除、无替换/重排）。
// 可删片段 = 语气词串（嗯呃哎唉哦噢喔啊呀嘛，可连续）+ 口癖词（那个/这个/就是说/
// 然后/对吧/是吧，(然后)+ 重复也算）+ 纯标点/空白串 的任意组合。指示用法
// （那个方案）能不能删由提示词约束——护栏只负责“删掉的都是白名单片段”，
// 防模型借机删实词（护栏之外的删改仍走编辑距离路径）
static bool isFillerSpan(const QString &span)
{
    static const QStringList tokens = {QStringLiteral("就是说"), QStringLiteral("那个"),
                                       QStringLiteral("这个"), QStringLiteral("然后"),
                                       QStringLiteral("对吧"), QStringLiteral("是吧")};
    static const QString interj = QStringLiteral("嗯呃哎唉哦噢喔啊呀嘛");
    static const QString punct =
        QStringLiteral("，。！？；：、…,.!?;: \t　");
    int p = 0;
    while (p < span.size()) {
        bool matched = false;
        for (const QString &t : tokens) {
            if (span.mid(p).startsWith(t)) {
                p += t.size();
                matched = true;
                break;
            }
        }
        if (matched)
            continue;
        if (interj.contains(span.at(p))) {
            while (p < span.size() && interj.contains(span.at(p)))
                ++p;
            continue;
        }
        if (punct.contains(span.at(p))) {
            while (p < span.size() && punct.contains(span.at(p)))
                ++p;
            continue;
        }
        return false;
    }
    return true;
}

static bool isFillerRemovalOnly(const QString &orig, const QString &corr)
{
    if (corr.isEmpty() || orig.size() <= corr.size())
        return false; // 必须是纯删除且不能删空
    int i = 0, j = 0;
    bool any = false;
    while (i < orig.size() && j < corr.size()) {
        if (orig.at(i) == corr.at(j)) {
            ++i;
            ++j;
            continue;
        }
        // 收集本段被删除的字符，直到与 corr 重新对齐
        const int delStart = i;
        while (i < orig.size() && orig.at(i) != corr.at(j))
            ++i;
        if (i - delStart > 12 || !isFillerSpan(orig.mid(delStart, i - delStart)))
            return false;
        any = true;
    }
    if (i < orig.size()) { // 尾部剩余同样必须是白名单片段
        if (!isFillerSpan(orig.mid(i)))
            return false;
        any = true;
    }
    return any && j == corr.size();
}

// 简易数字解析（1~999）：中文 一~九/十/十一~十九/X十/X十Y 与 ASCII 数字；
// 解析失败返回 -1。百/千/万不在表内——“百分之三十”根本匹配不上
static int parseSmallNum(const QString &s)
{
    if (s.isEmpty())
        return -1;
    bool allDigit = true;
    for (const QChar c : s)
        if (!c.isDigit()) {
            allDigit = false;
            break;
        }
    if (allDigit) {
        const int v = s.toInt();
        return (v > 0 && v <= 999) ? v : -1;
    }
    static const QString kDigits = QStringLiteral("零一二三四五六七八九");
    const auto single = [](QChar c) -> int {
        const int v = kDigits.indexOf(c);
        return v > 0 ? v : -1; // 零(0) 不作分子/分母
    };
    if (s == QStringLiteral("十"))
        return 10;
    // 百位（一百/二百五十/一百八十/一百一十五，≤999）：角度换写需要 180 等
    const int hundredPos = s.indexOf(QStringLiteral("百"));
    if (hundredPos >= 0) {
        const QString head = s.left(hundredPos);
        const QString rest = s.mid(hundredPos + 1);
        // 头必须有数字（“百度一下”的裸“百”解析失败即跳过，不误转 100°）
        if (head.isEmpty() || head.size() > 1 || rest.contains(QStringLiteral("百")))
            return -1;
        const int hi = single(head.at(0));
        if (hi <= 0)
            return -1;
        int v = hi * 100;
        if (rest.isEmpty())
            return v;
        const int tenPos = rest.indexOf(QStringLiteral("十"));
        if (tenPos >= 0) {
            const QString rHead = rest.left(tenPos);
            const QString rTail = rest.mid(tenPos + 1);
            if (rHead.size() > 1 || rTail.size() > 1)
                return -1;
            const int mid = rHead.isEmpty() ? 1 : single(rHead.at(0));
            if (mid <= 0)
                return -1;
            v += mid * 10;
            if (rTail.isEmpty())
                return v <= 999 ? v : -1;
            const int lo = single(rTail.at(0));
            return lo > 0 && v + lo <= 999 ? v + lo : -1;
        }
        const int lo = single(rest.at(0));
        return lo > 0 ? v + lo : -1;
    }
    const int tenPos = s.indexOf(QStringLiteral("十"));
    if (tenPos >= 0) {
        const QString head = s.left(tenPos);
        const QString tail = s.mid(tenPos + 1);
        if (tail.size() > 1 || head.size() > 1)
            return -1;
        const int lo = tail.isEmpty() ? 0 : single(tail.at(0));
        if (lo < 0)
            return -1;
        if (head.isEmpty())
            return 10 + lo; // 十一~十九
        const int hi = single(head.at(0));
        if (hi < 0)
            return -1;
        return hi * 10 + lo; // 二十/二十一/九十九
    }
    return s.size() == 1 ? single(s.at(0)) : -1;
}

// 有专用 Unicode 字形的分数；没有的返回空（调用方退回 y/x 形式）
static QString fractionGlyph(int num, int den)
{
    if (den < 2 || den > 99 || num < 1 || num > 99)
        return QString();
    const int key = den * 100 + num;
    switch (key) {
    case 201: return QStringLiteral("½");
    case 301: return QStringLiteral("⅓");
    case 302: return QStringLiteral("⅔");
    case 401: return QStringLiteral("¼");
    case 403: return QStringLiteral("¾");
    case 501: case 502: case 503: case 504:
        return QString(QChar(0x2155 + (num - 1))); // ⅕⅖⅗⅘
    case 601: return QStringLiteral("⅙");
    case 605: return QStringLiteral("⅚");
    case 701: return QStringLiteral("⅐");
    case 801: case 803: case 805: case 807:
        return QString(QChar(0x215B + ((num - 1) / 2))); // ⅛⅜⅝⅞（奇分子）
    case 901: return QStringLiteral("⅑");
    case 1001: return QStringLiteral("⅒");
    default: return QString();
    }
}

// 口语分数换写（确定性后处理，不依赖模型）：“X分之Y” → 专用字形（½⅔…）或 Y/X。
// 解析不出（含百分之/千分之等）原样保留
static QString applySpokenFractions(const QString &text)
{
    static const QRegularExpression re(
        QStringLiteral("([零一二三四五六七八九十]{1,3}|[0-9]{1,3})分之"
                       "([零一二三四五六七八九十]{1,3}|[0-9]{1,3})"));
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const int den = parseSmallNum(m.captured(1));
        const int num = parseSmallNum(m.captured(2));
        if (den < 2 || num < 1)
            continue; // 解析失败/整数形式：保持原文
        QString rep = fractionGlyph(num, den);
        if (rep.isEmpty())
            rep = QStringLiteral("%1/%2").arg(num).arg(den);
        out += text.mid(last, m.capturedStart() - last);
        out += rep;
        last = m.capturedEnd();
    }
    out += text.mid(last);
    return out;
}

// 口语角度换写（确定性，不依赖模型）：“九十度”→90°、“一百八十度”→180°。
// 只转换 中文数字(二~九百九十九)+度；“一度”是常用副词（一度下降/一度犹豫）不转；
// 温度/制度/程度等“度”前无数字本就匹配不上，原样保留
static QString applySpokenDegrees(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("([一二三四五六七八九十百]{1,4})度"));
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const int v = parseSmallNum(m.captured(1));
        if (v < 2)
            continue;
        out += text.mid(last, m.capturedStart() - last);
        out += QStringLiteral("%1°").arg(v);
        last = m.capturedEnd();
    }
    out += text.mid(last);
    return out;
}

// 口述上下标记法（确定性，不依赖模型）：“CO下标2”→CO₂、“x下标1”→x₁、
// “10上标3”→10³。“下标”后无数字（讨论术语本身）不匹配，原样保留
static QString applySpokenScripts(const QString &text)
{
    static const QRegularExpression re(
        QStringLiteral("([下上])标\\s*([0-9]+|[一二三四五六七八九])"));
    static const QString cjkDigits = QStringLiteral("一二三四五六七八九");
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const bool sub = m.captured(1) == QChar(0x4E0B); // 下（ QLatin1Char 装不下汉字）
        const QString num = m.captured(2);
        QString digits;
        bool ok = true;
        if (num.at(0).isDigit()) {
            for (const QChar c : num) {
                const QChar s = scriptDigit(c, sub);
                if (s.isNull()) {
                    ok = false;
                    break;
                }
                digits += s;
            }
        } else {
            const int v = cjkDigits.indexOf(num.at(0));
            const QChar s = v >= 0 ? scriptDigit(QChar(QLatin1Char('1' + v)), sub) : QChar();
            if (!s.isNull())
                digits = s;
            else
                ok = false;
        }
        if (!ok)
            continue;
        out += text.mid(last, m.capturedStart() - last);
        out += digits;
        last = m.capturedEnd();
    }
    out += text.mid(last);
    return out;
}

// 字幕单行最大“可见字数”（不计空格）。一句太长会撑满画面，按标点/语义停顿拆成多条。
constexpr int kMaxCueChars = 16;

// 字幕显示约定（2026-10-19 用户定案）：句读标点不出现在字幕文本里——
// 分句用标点定位切分点，切完即弃。只去句尾成串标点，句中数字/版本号不受影响。
static QString stripSentencePunct(const QString &s)
{
    static const QString marks = QStringLiteral("，。！？；：、…,.!?;:");
    QString t = s;
    while (!t.isEmpty() && marks.contains(t.right(1)))
        t.chop(1);
    return t.trimmed();
}

// 全文去句读（短行不拆条时用）：与 splitAtPunctuation 同一套边界判定，
// 命中的标点一律删除——数字内部的小数点、时间冒号等有守卫不会误伤。
// 连续点串（...）视作省略号一并删除
// 连续点串（.../。。。/……混合）归一成单个句号：后续去标点/断句按常规处理，
// 避免 run 尾点残留成“等一下.然后”
static QString collapseDotRuns(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("[\\.。…]{2,}"));
    QString out = text;
    out.replace(re, QStringLiteral("。"));
    return out;
}

static QString stripSentencePunctAll(const QString &text)
{
    static const QString cjkMarks = QStringLiteral("，。！？；：、…");
    const QString src = collapseDotRuns(text);
    QString out;
    for (int i = 0; i < src.size(); ++i) {
        const QChar c = src.at(i);
        bool drop = cjkMarks.contains(c);
        if (!drop && (c == QLatin1Char(',') || c == QLatin1Char('!')
                      || c == QLatin1Char('?') || c == QLatin1Char(';')))
            drop = true;
        if (!drop && c == QLatin1Char('.')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace())
            && (i == 0 || !src.at(i - 1).isDigit()))
            drop = true;
        if (!drop && c == QLatin1Char(':')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace()))
            drop = true;
        if (!drop)
            out += c;
    }
    return out.trimmed();
}

static int visibleLength(const QString &s)
{
    int n = 0;
    for (const QChar c : s)
        if (!c.isSpace())
            ++n;
    return n;
}

// 标点断句（标点本身不进分段文本——字幕不显示句读）。连续点串先归一成句号。
static QStringList splitAtPunctuation(const QString &text)
{
    QStringList out;
    QString cur;
    static const QString cjkMarks = QStringLiteral("，。！？；：、…");
    const QString src = collapseDotRuns(text);
    for (int i = 0; i < src.size(); ++i) {
        const QChar c = src.at(i);
        bool boundary = cjkMarks.contains(c);
        if (!boundary && (c == QLatin1Char(',') || c == QLatin1Char('!')
                          || c == QLatin1Char('?') || c == QLatin1Char(';')))
            boundary = true;
        // 英文句点只在“句末+后接空格/结尾”时断，避免把 3.14 拆成两段；
        // 冒号同理，避免把 12:30 拆开
        if (!boundary && c == QLatin1Char('.')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace())
            && (i == 0 || !src.at(i - 1).isDigit()))
            boundary = true;
        if (!boundary && c == QLatin1Char(':')
            && (i + 1 >= src.size() || src.at(i + 1).isSpace()))
            boundary = true;
        if (boundary) {
            const QString s = stripSentencePunct(cur);
            if (!s.isEmpty())
                out << s;
            cur.clear();
        } else {
            cur += c;
        }
    }
    const QString tail = stripSentencePunct(cur);
    if (!tail.isEmpty())
        out << tail;
    return out;
}

// 没有标点的长句：在语义连接词前拆开（靠近句中最优，左右都不少于 4 字）。
static QStringList splitAtConjunction(const QString &text)
{
    static const QStringList marks = {
        QStringLiteral("所以"), QStringLiteral("因此"), QStringLiteral("但是"),
        QStringLiteral("然后"), QStringLiteral("因为"), QStringLiteral("也就是"),
        QStringLiteral("也就是说"), QStringLiteral("如果"), QStringLiteral("那么"),
        QStringLiteral("不过"), QStringLiteral("其实"), QStringLiteral("例如"),
        QStringLiteral("比如"), QStringLiteral("其中"), QStringLiteral("并且"),
        QStringLiteral("而且"), QStringLiteral("同时"), QStringLiteral("接下来")};
    int best = -1;
    QString bestMark;
    const int mid = text.size() / 2;
    for (const QString &m : marks) {
        int from = 0;
        while (true) {
            const int pos = text.indexOf(m, from);
            if (pos < 0)
                break;
            const int left = visibleLength(text.left(pos));
            const int right = visibleLength(text.mid(pos + m.size()));
            if (left >= 4 && right >= 3
                && (best < 0 || qAbs(pos - mid) < qAbs(best - mid))) {
                best = pos;
                bestMark = m;
            }
            from = pos + m.size();
        }
    }
    if (best <= 0)
        return {text};
    QStringList out;
    out << text.left(best).trimmed();
    out << text.mid(best).trimmed();
    return out;
}

// 把一条长字幕拆成多条：优先按逗号/句号，没有标点时按连接词；
// 时间轴按可见字数比例分配，关键词落到包含它的那一段。
static QVector<Subtitle::Cue> splitCueForDisplay(const Subtitle::Cue &cue)
{
    if (visibleLength(cue.text) <= kMaxCueChars) {
        // 短行不拆条（避免 2~3 字碎条一闪而过），但句读标点同样不进字幕文本；
        // 纯标点文本返回空——finishJob 对空结果回退保留原文（宁可留标点不出空字幕）
        Subtitle::Cue c = cue;
        c.text = stripSentencePunctAll(cue.text);
        return c.text.isEmpty() ? QVector<Subtitle::Cue>()
                                : QVector<Subtitle::Cue>{c};
    }
    QStringList parts;
    for (const QString &seg : splitAtPunctuation(cue.text)) {
        if (visibleLength(seg) <= kMaxCueChars) {
            parts << seg;
            continue;
        }
        // 标点切完仍长：在语义连接词处再拆一次；拆不动就保留
        const QStringList sub = splitAtConjunction(seg);
        if (sub.size() == 2 && !sub.at(0).isEmpty() && !sub.at(1).isEmpty()) {
            parts << sub.at(0);
            // 右半仍超长时递归再拆一轮（避免无限递归）
            if (visibleLength(sub.at(1)) > kMaxCueChars) {
                const QStringList sub2 = splitAtConjunction(sub.at(1));
                if (sub2.size() == 2 && !sub2.at(0).isEmpty() && !sub2.at(1).isEmpty()) {
                    parts << sub2.at(0);
                    parts << sub2.at(1);
                } else {
                    parts << sub.at(1);
                }
            } else {
                parts << sub.at(1);
            }
        } else {
            parts << seg;
        }
    }
    // 去掉空段/碎段（≤2 字并回前一段，避免“x一”“y一”这类碎条一闪而过）
    QStringList merged;
    for (const QString &p : parts) {
        if (p.isEmpty())
            continue;
        if (visibleLength(p) <= 2 && !merged.isEmpty()) {
            merged.last() += p;
        } else {
            merged << p;
        }
    }
    if (merged.size() <= 1) {
        // 走到这里的长行基本无标点；同样过一遍全文去句读保持口径一致
        Subtitle::Cue c = cue;
        c.text = stripSentencePunctAll(cue.text);
        return c.text.isEmpty() ? QVector<Subtitle::Cue>()
                                : QVector<Subtitle::Cue>{c};
    }

    // 按可见字数比例分配时长；每段至少 1ms，保证时间轴严格递增
    const qint64 totalMs = qMax<qint64>(1, cue.end - cue.start);
    QVector<int> weights;
    int sum = 0;
    for (const QString &p : merged) {
        const int w = qMax(1, visibleLength(p));
        weights << w;
        sum += w;
    }
    QVector<Subtitle::Cue> out;
    qint64 used = 0;
    for (int i = 0; i < merged.size(); ++i) {
        Subtitle::Cue c = cue;
        c.text = merged.at(i);
        c.keywords.clear();
        if (i == merged.size() - 1) {
            c.end = cue.end;
        } else {
            used += totalMs * weights.at(i) / sum;
            c.end = cue.start + qMax<qint64>(1, used);
        }
        c.start = (i == 0) ? cue.start : out.last().end;
        if (c.end <= c.start)
            c.end = c.start + 1;
        out << c;
    }
    // 关键词只放到实际包含它的那一段；都不包含则放第一段（保持高亮可编辑）
    for (const QString &kw : cue.keywords) {
        bool placed = false;
        for (Subtitle::Cue &c : out)
            if (c.text.contains(kw, Qt::CaseInsensitive)) {
                c.keywords << kw;
                placed = true;
                break;
            }
        if (!placed && !out.isEmpty())
            out.first().keywords << kw;
    }
    return out;
}

} // namespace

TextPolisher::TextPolisher(QObject *parent)
    : QObject(parent)
{
    m_cli = LlmUtils::locateLlamaCli();
    m_model = LlmUtils::locateGguf(AppSettings::polishModelPath(),
                                   QStringList{QStringLiteral("1.5b")});
    if (onlineAvailable()) {
        // 在线优先；本地作为失败回退（未配置本地模型时只走在线）
        Logger::instance().info(
            QStringLiteral("AI 校对：已就绪（在线 %1 @ %2；%3）")
                .arg(LlmUtils::onlineChatModel(), LlmUtils::onlineChatEndpoint(),
                     localAvailable() ? QStringLiteral("失败回退本地 Qwen")
                                      : QStringLiteral("本地 Qwen 未就绪，仅在线")));
    } else if (localAvailable()) {
        const QString via = LlamaServer::instance().available()
            ? QStringLiteral("常驻 llama-server（不可用时回退 llama-cli）")
            : QStringLiteral("llama-cli 进程");
        Logger::instance().info(QStringLiteral("AI 校对：已就绪(本地 %1，经 %2)")
                                    .arg(QFileInfo(m_model).fileName(), via));
    } else if (m_model.isEmpty()) {
        // 常见原因：从不含 tools/llama 的旧目录启动（模型不随 exe 走）
        Logger::instance().info(QStringLiteral(
            "AI 校对：暂不启用（未配置在线 API Key，也未找到 1.5B 本地模型；"
            "可在 设置→在线 API 填 Key，或用 tools/download_llm_models.sh 下载模型）"));
    } else {
        Logger::instance().info(QStringLiteral(
            "AI 校对：暂不启用（未配置在线 API Key，且未找到 llama-server.exe / llama-cli.exe；"
            "请确认程序从含 tools/llama 的目录运行）"));
    }
}

TextPolisher::~TextPolisher()
{
    stop();
}

bool TextPolisher::onlineAvailable() const
{
    // 在线 API 的可用判据沿用全项目口径：配置了 Key 即认为可用。
    // 实际请求失败时 processQueue 会回退本地 Qwen。
    return !AppSettings::llmApiKey().trimmed().isEmpty();
}

bool TextPolisher::localAvailable() const
{
    // 模型是本地通道的前提；推理通道二选一：常驻 server 或 llama-cli 进程
    if (m_model.isEmpty() || !QFileInfo::exists(m_model))
        return false;
    if (LlamaServer::instance().available())
        return true;
    return !m_cli.isEmpty() && QFileInfo::exists(m_cli);
}

bool TextPolisher::available() const
{
    return onlineAvailable() || localAvailable();
}

void TextPolisher::polishAsync(const QString &videoPath, const QVector<Subtitle::Cue> &cues)
{
    if (!available() || cues.isEmpty() || videoPath.isEmpty())
        return;
    // 一轮新的校对（队列与在途全空）重新尝试在线；上一轮失败过不再拖累这一轮
    if (m_inFlights.isEmpty() && m_queue.isEmpty())
        m_onlineDown.store(false);
    m_queue.append({videoPath, cues});
    processQueue();
}

void TextPolisher::cancelFor(const QString &videoPath)
{
    if (videoPath.isEmpty())
        return;
    // 该视频的排队校对块直接丢弃
    for (int i = m_queue.size() - 1; i >= 0; --i)
        if (m_queue.at(i).path == videoPath)
            m_queue.removeAt(i);
    // 在途块精确作废：只作废该视频的（其它视频的并行块不受影响），worker/finishJob
    // 检测到 cancel 置位后静默丢弃；从在途表摘除即释放并行槽
    bool hit = false;
    for (const InFlight &f : m_inFlights)
        if (f.path == videoPath) {
            f.cancel->store(true);
            hit = true;
        }
    m_inFlights.erase(std::remove_if(m_inFlights.begin(), m_inFlights.end(),
                                     [&videoPath](const InFlight &f) {
                                         return f.path == videoPath;
                                     }),
                      m_inFlights.end());
    if (hit)
        processQueue(); // 腾出的并行槽立即补位
}

void TextPolisher::stop()
{
    m_generation.invalidate(); // 全局作废：worker 检测后自行杀进程退出
    m_queue.clear();
    m_inFlights.clear();
}

void TextPolisher::processQueue()
{
    if (m_queue.isEmpty() || !available())
        return;
    const bool useOnline = onlineAvailable() && !m_onlineDown.load();
    const bool localReady = localAvailable();
    // 常驻服务懒启动（异步，加载约 10s）：此前用 available() 在排队时判定——服务
    // 从未被启动过时恒为 false，导致每块都走 llama-cli 冷加载（~10s/块），“常驻
    // 优先”永远休眠。改为本地可用且在线不可用（或本轮在线已挂）时排队即拉起；
    // 就绪判定交给 runServerChunk 的 waitForReady（等待/失败回退 cli 语义不变）。
    if (localReady && !useOnline)
        LlamaServer::instance().ensureStarted();
    // 派发：server 通道允许 2 块并行（llama-server --parallel 2 双槽；块间相互独立，
    // 写回按三元组匹配与完成顺序无关）；在线/cli 通道保持串行
    while (!m_queue.isEmpty()) {
        const int cap = (!useOnline && localReady) ? 2 : 1;
        if (m_inFlights.size() >= cap)
            return;
        dispatchJob(m_queue.takeFirst(), useOnline, localReady);
    }
}

void TextPolisher::dispatchJob(const Job &job, bool useOnline, bool localReady)
{
    const int gen = m_generation.next();
    InFlight f{gen, job.path, std::make_shared<std::atomic<bool>>(false)};
    m_inFlights.append(f);
    auto cancel = f.cancel;
    const QString prompt = buildPrompt(job.cues);
    const int expected = job.cues.size();
    const int maxTokens = qBound(512, expected * 80, 4096);
    // m_proc 共享指针：stop() 兜底杀 cli 进程（server 通道无进程）；并行下只跟踪
    // 最近一个，真正的收尾靠全局代次作废 + worker 自杀
    auto proc = std::make_shared<QProcess>();
    m_proc = proc;
    proc->setProgram(m_cli);
    proc->setArguments({QStringLiteral("-m"), m_model,
                        QStringLiteral("--temp"), QStringLiteral("0.1"),
                        QStringLiteral("-c"), QStringLiteral("8192"),
                        QStringLiteral("-n"), QString::number(maxTokens),
                        QStringLiteral("--no-display-prompt"),
                        QStringLiteral("-st"), // 新版 llama-cli：单轮生成完即退出（缺省会进交互等 stdin）
                        QStringLiteral("-p"), prompt});
    const bool useServer = localReady; // 就绪判定在 runServerChunk 的 waitForReady
    QtConcurrent::run([this, proc, gen, cancel, job, expected, prompt, maxTokens,
                       localReady, useServer, useOnline]() {
        auto stale = [&]() {
            return gen != m_generation.current() || cancel->load();
        };
        QVector<QString> lines;
        bool done = false;
        if (useOnline) {
            done = runOnlineChunk(expected, prompt, maxTokens, &lines);
            if (stale())
                return; // stop()/cancelFor() 已作废：结果丢弃
            if (!done) {
                // 本轮第一次在线失败：提示一次并让余下块直接走本地，不再逐块等超时
                if (!m_onlineDown.exchange(true)) {
                    const QString path = job.path;
                    QMetaObject::invokeMethod(
                        this, [this, path]() { emit onlineFallback(path); },
                        Qt::QueuedConnection);
                }
            }
        }
        if (!done && localReady) {
            if (useServer) {
                done = runServerChunk(gen, expected, prompt, maxTokens, &lines);
                if (stale())
                    return; // stop()/cancelFor() 已作废：结果丢弃，不回退不收尾
            }
            if (!done) {
                // 本地回退：llama-cli 进程路径。双块并行双双回退时必须串行
                //（两个 llama-cli 同时跑内存翻倍、互相拖慢），全局信号量闸住
                static QSemaphore kCliSlot(1);
                kCliSlot.acquire();
                if (stale()) {
                    kCliSlot.release();
                    return;
                }
                proc->start();
                if (!proc->waitForStarted(15000)) {
                    kCliSlot.release();
                    QMetaObject::invokeMethod(
                        this,
                        [this, gen, cancel, job]() { finishJob(gen, cancel, job, {}); },
                        Qt::QueuedConnection);
                    return;
                }
                QByteArray out;
                while (proc->state() == QProcess::Running) {
                    if (stale()) { // stop() 已叫停：杀进程并放弃
                        proc->kill();
                        proc->waitForFinished(3000);
                        kCliSlot.release();
                        return;
                    }
                    if (proc->waitForReadyRead(200))
                        out += proc->readAllStandardOutput();
                    else
                        proc->readAllStandardError(); // 排空日志
                }
                out += proc->readAllStandardOutput();
                lines = LlmUtils::parseNumberedLines(QString::fromUtf8(out), expected);
                kCliSlot.release();
            }
        }
        QMetaObject::invokeMethod(
            this,
            [this, gen, cancel, job, lines]() { finishJob(gen, cancel, job, lines); },
            Qt::QueuedConnection);
    });
}

// 本地 llama-server 通道（worker 线程内调用）：等服务就绪 → GUI 线程发 HTTP →
// 信号量等结果。返回 false = 服务不可用/失败（调用方回退 cli 进程路径）。
bool TextPolisher::runServerChunk(int gen, int expected, const QString &prompt, int maxTokens,
                                  QVector<QString> *lines)
{
    auto &srv = LlamaServer::instance();
    if (!srv.waitForReady(60000))
        return false; // 启动失败/超时（原因已由 server 记日志）
    auto sem = std::make_shared<QSemaphore>();
    auto out = std::make_shared<QString>();
    auto err = std::make_shared<QString>();
    // 网络请求必须在 GUI 线程发起（QNetworkAccessManager 归属约束）。捕获全用
    // shared_ptr 不持 this：TextPolisher 可能先于回调销毁（单例 srv 生命周期=进程，安全）。
    QMetaObject::invokeMethod(
        qApp,
        [&srv, sem, out, err, prompt, maxTokens]() {
            srv.touch(); // 重置 10 分钟空闲倒计时
            LlmUtils::ChatParams p;
            p.endpoint = srv.endpoint();
            p.model = srv.modelId();
            p.serviceLabel = QStringLiteral("本地 llama-server");
            p.temperature = 0.1;
            p.maxNewTokens = maxTokens;
            p.stream = false;
            p.timeoutMs = 120000;
            LlmUtils::postChat(prompt, p,
                               [out, sem](const QString &r) { *out = r; sem->release(); },
                               [err, sem](const QString &e) { *err = e; sem->release(); });
        },
        Qt::QueuedConnection);
    // 等待上限 = 服务超时 + 余量。取消无法中断在途请求（有界：1.5B 一块几十秒），
    // acquire 返回后 worker 交还控制权时按代次丢弃——与旧 cli 路径的取消粒度一致。
    if (!sem->tryAcquire(1, 150000))
        *err = QStringLiteral("等待本地服务响应超时");
    Q_UNUSED(gen);
    if (!err->isEmpty()) {
        Logger::instance().warn(
            QStringLiteral("AI 校对：本地 llama-server 调用失败（%1），本块回退 llama-cli")
                .arg(*err));
        return false;
    }
    *lines = LlmUtils::parseNumberedLines(*out, expected);
    return true;
}

// 在线 API 通道（worker 线程内调用）：请求经 GUI 线程发出，信号量等结果。
// 返回 false = 网络/HTTP 失败或返回无法按行解析 → 调用方回退本地 Qwen。
bool TextPolisher::runOnlineChunk(int expected, const QString &prompt, int maxTokens,
                                  QVector<QString> *lines)
{
    // 免费在线模型在高峰会返回 429（该模型访问量过大）：同一块重试（3s/8s），
    // 仍失败才回退本地。认证失败/网络断开不重试，直接回退。
    // 默认模型即稳定的非推理快照 glm-4-flash-250414（2026-10-19 起全局默认，逐行输出
    // 不会被 reasoning token 挤占）；用户显式配置的模型一律尊重。
    const QString model = LlmUtils::onlineChatModel();
    QString lastErr;
    static const int kRetryDelayMs[3] = {5000, 15000, 30000};
    for (int attempt = 0; attempt < 4; ++attempt) {
        auto sem = std::make_shared<QSemaphore>();
        auto out = std::make_shared<QString>();
        auto err = std::make_shared<QString>();
        // 参数在 GUI 线程读取（AppSettings/QNetworkAccessManager 同线程约束）；
        // 捕获全用 shared_ptr 不持 this，TextPolisher 先销毁也不会让回调悬垂。
        QMetaObject::invokeMethod(
            qApp,
            [sem, out, err, prompt, maxTokens, model]() {
                LlmUtils::ChatParams p;
                p.endpoint = LlmUtils::onlineChatEndpoint();
                p.model = model;
                p.serviceLabel = QStringLiteral("在线 AI 校对");
                p.temperature = 0.1;
                p.maxNewTokens = maxTokens;
                p.stream = true; // 流式：长生成不会被传输超时误杀，ok 收到的是全文
                p.timeoutMs = 180000;
                LlmUtils::postChat(prompt, p,
                                   [out, sem](const QString &r) { *out = r; sem->release(); },
                                   [err, sem](const QString &e) { *err = e; sem->release(); });
            },
            Qt::QueuedConnection);
        if (!sem->tryAcquire(1, 190000))
            *err = QStringLiteral("等待在线响应超时");
        if (err->isEmpty()) {
            *lines = LlmUtils::parseNumberedLines(*out, expected);
            if (!lines->isEmpty())
                return true;
            lastErr = QStringLiteral("返回无法按行解析");
        } else {
            lastErr = *err;
        }
        const bool rateLimited = lastErr.contains(QStringLiteral("429"))
                                 || lastErr.contains(QStringLiteral("访问量过大"))
                                 || lastErr.contains(QStringLiteral("请求过于频繁"));
        if (!rateLimited)
            break;
        if (attempt < 3)
            QThread::msleep(kRetryDelayMs[attempt]);
    }
    Logger::instance().warn(
        QStringLiteral("AI 校对：在线模型调用失败（%1），本块回退本地 Qwen").arg(lastErr));
    return false;
}

void TextPolisher::finishJob(int gen, const std::shared_ptr<std::atomic<bool>> &cancel,
                             const Job &job, const QVector<QString> &linesIn)
{
    if (gen != m_generation.current() || cancel->load())
        return; // 已被 stop()/cancelFor() 作废
    // 从在途表摘除本块（按代次定位；cancelFor 已摘除的找不到即跳过）
    for (int i = 0; i < m_inFlights.size(); ++i)
        if (m_inFlights.at(i).gen == gen) {
            m_inFlights.removeAt(i);
            break;
        }
    int changed = 0;
    // 模型返回空（稀疏输出下“一行都没错”，或输出无法解析）→ 按全空行处理：
    // 修正为零，但确定性后处理与写回照常——否则去标点/换写规则对该块失效
    QVector<QString> lines = linesIn;
    if (lines.isEmpty())
        lines = QVector<QString>(job.cues.size());
    if (lines.size() == job.cues.size()) {
        // ① 原位采纳修正（护栏逐行把关），不动时间轴
        QVector<Subtitle::Cue> cues = job.cues;
        for (int i = 0; i < cues.size(); ++i) {
            const QString &orig = cues.at(i).text;
            const QString &corr = lines.at(i);
            // 数学记号规范化（阿尔法→α、派→π、等于→=）会改变字符数，走单独放行路径；
            // 下标/上标纯换写（CO2→CO₂、x一→x₁）、读法在场的分数换写（二分之一→½）、
            // 口头冗余纯删除（嗯那个→删）同理；普通文本仍受编辑距离/数字格式护栏约束
            const bool math = isMathNormalization(orig, corr);
            const bool script = isPureScriptSwap(orig, corr)
                                || isFractionConversion(orig, corr);
            const bool filler = isFillerRemovalOnly(orig, corr);
            if (!corr.isEmpty() && corr != orig
                && (math || script || filler || editDistanceWithinLimit(orig, corr))
                && (math || script || filler || !isFormatNormalization(orig, corr))) {
                cues[i].text = corr;
                ++changed;
            }
        }
        // ② 确定性后处理（模型做没做都兜底）：全角→半角（格式规范化）+
        // “X分之Y”→½/y-x（口语分数换写）+ “九十度”→90°（角度换写）+
        // “CO下标2”→CO₂（口述上下标记法）；不匹配的原样保留
        for (int i = 0; i < cues.size(); ++i)
            cues[i].text = applyWidthNormalization(
                applySpokenDegrees(applySpokenFractions(applySpokenScripts(
                    cues.at(i).text))));
        // ③ 碎条预合并：≤2 可见字碎条（如“x一”“y一”）并回前一条；前条以“开放
        // 字”收尾（等/在/和/把…，劈词断句“等于”切成“等|于”）也并回——合并后
        // 均 ≤24 可见字。存量劈句重跑一次优化即可修复，不必重识别。前条的匹配键
        // 仍是其原始三元组（start/end/原文），合并只改校对输入与显示区间（end 取较大者）
        QVector<Subtitle::Cue> merged;
        merged.reserve(cues.size());
        QVector<int> mergedSrc;                    // merged 行 → 原始首行下标（匹配键）
        QVector<int> mergedIndexOf(cues.size(), -1);
        QVector<int> absorbed;                     // 被吸收碎条的原始下标
        for (int i = 0; i < cues.size(); ++i) {
            if (!merged.isEmpty()
                && (visibleLength(cues.at(i).text) <= 2
                    || Subtitle::endsWithOpenClassChar(merged.last().text))
                && visibleLength(merged.last().text) + visibleLength(cues.at(i).text)
                       <= 24) {
                merged.last().text += cues.at(i).text;
                merged.last().end = qMax(merged.last().end, cues.at(i).end);
                absorbed << i;
                mergedIndexOf[i] = merged.size() - 1;
                continue;
            }
            merged << cues.at(i);
            mergedSrc << i;
            mergedIndexOf[i] = merged.size() - 1;
        }
        // ④ 替换：只在存储行仍是“提交校对时的原文”才写——校对期间用户手改过的行
        // 不能被迟到的修正覆盖（手动校对时用户常边跑边看边改）
        QVector<Subtitle::Cue> store = SubtitleStore::instance().cues(job.path);
        int splitCount = 0;
        QVector<bool> landed(merged.size(), false);
        for (int m = 0; m < merged.size(); ++m) {
            const Subtitle::Cue &orig = job.cues.at(mergedSrc.at(m));
            int pos = -1;
            for (int k = 0; k < store.size(); ++k) {
                if (store.at(k).start == orig.start && store.at(k).end == orig.end
                    && store.at(k).text == orig.text) {
                    pos = k;
                    break;
                }
            }
            if (pos < 0)
                continue;
            landed[m] = true;
            // 校对后的长句按逗号/句号（无标点时按语义连接词）拆成多条短字幕，
            // 单条显示不超过 16 个可见字；时间轴按字数比例分配
            QVector<Subtitle::Cue> parts = splitCueForDisplay(merged.at(m));
            if (parts.isEmpty())
                parts << merged.at(m);
            if (parts.size() > 1)
                ++splitCount;
            store.removeAt(pos);
            for (int k = parts.size() - 1; k >= 0; --k)
                store.insert(pos, parts.at(k));
        }
        // ⑤ 守卫式删行：前条成功落位且碎条行仍逐字等于提交时原文 → 删除碎条行；
        // 前条被用户编辑过（未落位）则保留碎条行，绝不丢用户的字
        int removedFragments = 0;
        for (int srcIdx : absorbed) {
            if (!landed.at(mergedIndexOf.at(srcIdx)))
                continue;
            const Subtitle::Cue &frag = job.cues.at(srcIdx);
            for (int k = 0; k < store.size(); ++k) {
                if (store.at(k).start == frag.start && store.at(k).end == frag.end
                    && store.at(k).text == frag.text) {
                    store.removeAt(k);
                    ++removedFragments;
                    break;
                }
            }
        }
        std::sort(store.begin(), store.end(),
                  [](const Subtitle::Cue &a, const Subtitle::Cue &b) {
                      return a.start != b.start ? a.start < b.start : a.end < b.end;
                  });
        SubtitleStore::instance().setCues(job.path, store);
        emit polished(job.path);
        Logger::instance().info(
            QStringLiteral("AI 校对：修正 %1/%2 行，分句 %3 条，并碎条 %4 条(%5)")
                .arg(changed)
                .arg(cues.size())
                .arg(splitCount)
                .arg(removedFragments)
                .arg(QFileInfo(job.path).fileName()));
    } else {
        Logger::instance().warn(QStringLiteral("AI 校对：行对齐失败，本窗口保留原文(%1 行 -> %2)")
                                    .arg(job.cues.size())
                                    .arg(lines.size()));
    }
    emit chunkFinished(job.path, changed); // 本块流程结束（成功/失败都通知，供按块计数的调用方推进）
    processQueue(); // 继续下一个窗口
}
