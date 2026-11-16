// GENERATED from src/subtitle/textpolisher.cpp — do not edit
#include <QChar>
#include <QRegularExpression>
#include <QString>

static bool isCjkNumeral(QChar c)
{
    return QStringLiteral("零一二三四五六七八九十百千万两").contains(c);
}

static QChar scriptDigit(QChar d, bool sub)
{
    static const QString sup = QStringLiteral("⁰¹²³⁴⁵⁶⁷⁸⁹");
    static const QString subChars = QStringLiteral("₀₁₂₃₄₅₆₇₈₉");
    const int v = d.digitValue();
    if (v < 0)
        return QChar();
    return sub ? subChars.at(v) : sup.at(v);
}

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

static QString applySpokenDegrees(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("(?<!第)([一二三四五六七八九十百]{1,4})度"));
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const int v = parseSmallNum(m.captured(1));
        if (v < 10)
            continue;
        out += text.mid(last, m.capturedStart() - last);
        out += QStringLiteral("%1°").arg(v);
        last = m.capturedEnd();
    }
    out += text.mid(last);
    return out;
}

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
