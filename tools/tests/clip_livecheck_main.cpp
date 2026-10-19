// ===== AI 自动断点 / 断点命名 真实 API 往返校验 =====
// 两段式：body 模式用真实 buildFindPrompt / buildLabelPrompt 生成请求体（与 App 发出的完全一致）
// 交给 curl；parse 模式把 API 原始响应按 App 的"行号. 标签"约定解析，验证可用性。
//   clip_livecheck.exe find  > request.json      （自动断点：整片字幕）
//   clip_livecheck.exe label > request.json      （断点命名：本地检测出的位置）
//   clip_livecheck.exe parse resp.json [find|label]
#include "clip_prompts_inline.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QTextStream>

#include <cstdio>

using namespace ClipPrompts;

namespace {

// 一份仿真的课堂字幕（数据结构课，含多道题与知识点，用于看模型切点是否合理）
QVector<Subtitle::Cue> scenarioCues()
{
    const QStringList texts = {
        QStringLiteral("同学们好，这节课我们来讲数据结构里的线性表"),
        QStringLiteral("先看第一题，顺序表和链表的区别是什么"),
        QStringLiteral("顺序表用一段连续的存储单元依次存放数据元素"),
        QStringLiteral("它的优点是支持随机访问，按下标就能直接定位"),
        QStringLiteral("缺点是插入和删除需要移动大量元素，代价是 O n"),
        QStringLiteral("链表则是用一组任意的存储单元来存放数据元素"),
        QStringLiteral("每个结点除了数据域还要存一个指针域指向后继"),
        QStringLiteral("链表插入删除只需要改指针，不需要移动元素"),
        QStringLiteral("但是链表不支持随机访问，找第 k 个元素要从头遍历"),
        QStringLiteral("所以顺序表适合查得多改得少的场景"),
        QStringLiteral("链表适合频繁插入删除的场景，这是第一题的结论"),
        QStringLiteral("接下来看第二题，栈和队列有什么不同"),
        QStringLiteral("栈是后进先出，只允许在栈顶进行插入和删除"),
        QStringLiteral("入栈叫 push，出栈叫 pop，都在同一端操作"),
        QStringLiteral("队列是先进先出，入队在队尾，出队在队头"),
        QStringLiteral("所以栈和队列的本质区别是操作受限的位置不同"),
        QStringLiteral("第三题我们看二叉树，先讲二叉树的性质"),
        QStringLiteral("二叉树每个结点最多有两个孩子，左右子树有顺序"),
        QStringLiteral("第 i 层最多有 2 的 i 减 1 次方个结点"),
        QStringLiteral("完全二叉树可以用数组顺序存储，不浪费空间"),
        QStringLiteral("最后讲二叉树的遍历，分前序中序和后序"),
        QStringLiteral("前序是根左右，中序是左根右，后序是左右根"),
        QStringLiteral("已知前序和中序可以唯一确定一棵二叉树"),
        QStringLiteral("这节课就讲到这里，大家课后把这三道题做一遍"),
    };
    QVector<Subtitle::Cue> cues;
    qint64 t = 8000;
    for (const QString &s : texts) {
        cues << Subtitle::Cue{t, t + 3500, s, {}};
        t += 22000; // 约 22s 一句，全片约 9 分钟
    }
    return cues;
}

// App 侧解析：LlmUtils::parseNumberedLineMap 的等价实现（^\s*\d+\s*[.、:：]\s*(.+)$）
QHash<int, QString> parseNumbered(const QString &raw)
{
    QHash<int, QString> map;
    static const QRegularExpression ansi(QStringLiteral("\x1b\\[[0-9;]*m"));
    const QString text = QString(raw).remove(ansi);
    static const QRegularExpression re(
        QStringLiteral("^\\s*(\\d+)\\s*[.、:：]\\s*(.+?)\\s*$"));
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QRegularExpressionMatch m = re.match(line);
        if (!m.hasMatch())
            continue;
        map.insert(m.captured(1).toInt(), m.captured(2));
    }
    return map;
}

QString apiBody(const QString &prompt)
{
    QJsonObject msg;
    msg.insert(QStringLiteral("role"), QStringLiteral("user"));
    msg.insert(QStringLiteral("content"), prompt);
    QJsonObject body;
    body.insert(QStringLiteral("model"), QStringLiteral("glm-4-flash-250414"));
    body.insert(QStringLiteral("temperature"), 0.2);
    body.insert(QStringLiteral("max_tokens"), 2048);
    body.insert(QStringLiteral("stream"), false);
    body.insert(QStringLiteral("thinking"),
                QJsonObject{{QStringLiteral("type"), QStringLiteral("disabled")}});
    body.insert(QStringLiteral("messages"), QJsonArray{msg});
    return QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact));
}

// 长视频字幕：把场景句循环加长到 ~200 句（约 70 分钟），用于逼出多段请求路径
QVector<Subtitle::Cue> longScenarioCues()
{
    const QVector<Subtitle::Cue> base = scenarioCues();
    QVector<Subtitle::Cue> cues;
    qint64 t = 5000;
    for (int round = 0; round < 9; ++round) {
        for (const Subtitle::Cue &c : base) {
            cues << Subtitle::Cue{t, t + 3500,
                                  QStringLiteral("%1（第 %2 轮）").arg(c.text).arg(round + 1),
                                  {}};
            t += 21000;
        }
    }
    return cues;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const QString mode = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();
    const QVector<Subtitle::Cue> cues = scenarioCues();

    // 诊断信息一律走 stderr：stdout 是给脚本重定向成 request.json 的请求体，
    // 混入一行本地编码的中文就会让 JSON 解析失败（实测 HTTP 400 Invalid UTF-8）。
    auto note = [](const QString &s) {
        std::fputs(s.toUtf8().constData(), stderr);
        std::fputc('\n', stderr);
    };

    if (mode == QStringLiteral("find")) {
        // 与 TaskManager 一致：目标数按全片时长推算，本段配额=目标数（单段场景）
        const qint64 duration = cues.constLast().end;
        const int target = targetCount(duration);
        note(QStringLiteral("目标断点数=%1（全片 %2s）").arg(target).arg(duration / 1000));
        out << apiBody(buildFindPrompt(cues, 0, cues.size(), QString(), target));
        out.flush();
        return 0;
    }
    // 多段路径：与 AiClipFinder::findAsync 相同的分段规则（按字数预算）+ 每段配额。
    // 直接把每段请求体写成文件（避免脚本再切分文本），并记录配额供脚本逐个发送。
    if (mode == QStringLiteral("chunks")) {
        if (argc < 3) {
            note(QStringLiteral("用法: chunks <输出目录>"));
            return 2;
        }
        const QString dir = QString::fromLocal8Bit(argv[2]);
        QDir().mkpath(dir);
        const QVector<Subtitle::Cue> longCues = longScenarioCues();
        const qint64 duration = longCues.constLast().end;
        const int target = targetCount(duration);
        const int total = static_cast<int>(longCues.size());
        QVector<QPair<int, int>> chunks;
        int base = 0, chars = 0;
        for (int i = 0; i < longCues.size(); ++i) {
            const int len = longCues.at(i).text.size() + 12;
            if (i > base && chars + len > 6000) {
                chunks << qMakePair(base, i - base);
                base = i;
                chars = 0;
            }
            chars += len;
        }
        chunks << qMakePair(base, longCues.size() - base);
        note(QStringLiteral("全片 %1s，字幕 %2 句，目标断点 %3 个，切出 %4 段")
                 .arg(duration / 1000)
                 .arg(total)
                 .arg(target)
                 .arg(chunks.size()));
        QString meta;
        for (int i = 0; i < chunks.size(); ++i) {
            const int share = qMax(2, target * chunks.at(i).second / qMax(1, total));
            const QString body = apiBody(buildFindPrompt(
                longCues, chunks.at(i).first, chunks.at(i).second,
                QStringLiteral("栈 队列"), share)); // 带关注点引导，验证 guidance 分支
            QFile f(QStringLiteral("%1/chunk_%2.json").arg(dir).arg(i + 1, 2, 10, QLatin1Char('0')));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                note(QStringLiteral("[FATAL] 写不了 %1").arg(f.fileName()));
                return 2;
            }
            f.write(body.toUtf8());
            f.close();
            meta += QStringLiteral("%1 %2\n").arg(i + 1).arg(share);
        }
        QFile mf(dir + QStringLiteral("/chunks.meta"));
        if (mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            mf.write(meta.toUtf8());
            mf.close();
        }
        return 0;
    }
    // 合并各段响应并按 App 约定解析，检查断点是否覆盖全片（而不是只切开头）
    if (mode == QStringLiteral("merge")) {
        if (argc < 3) {
            note(QStringLiteral("用法: merge <响应目录>"));
            return 2;
        }
        const QString dir = QString::fromLocal8Bit(argv[2]);
        const QVector<Subtitle::Cue> longCues = longScenarioCues();
        QString all;
        for (int i = 1;; ++i) {
            QFile f(QStringLiteral("%1/resp_chunk_%2.json")
                        .arg(dir).arg(i, 2, 10, QLatin1Char('0')));
            if (!f.exists())
                break;
            if (!f.open(QIODevice::ReadOnly))
                continue;
            const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
            all += doc.object().value(QStringLiteral("choices")).toArray().at(0).toObject()
                       .value(QStringLiteral("message")).toObject()
                       .value(QStringLiteral("content")).toString();
            all += QLatin1Char('\n');
        }
        if (all.trimmed().isEmpty()) {
            note(QStringLiteral("[FAIL] 没有可合并的响应"));
            return 1;
        }
        // 各段用整片全局行号，合并后按 start 排序、18s 内去重（与 AiClipFinder::finishChunks 同规则）
        const QHash<int, QString> rawMap = parseNumbered(all);
        QVector<QPair<qint64, QString>> found;
        for (auto it = rawMap.constBegin(); it != rawMap.constEnd(); ++it) {
            const int k = it.key();
            if (k < 1 || k > longCues.size())
                continue;
            const QString label = cleanLabel(it.value());
            if (label.isEmpty() || label == QStringLiteral("无"))
                continue;
            found << qMakePair(longCues.at(k - 1).start, label);
        }
        std::sort(found.begin(), found.end(),
                  [](const QPair<qint64, QString> &a, const QPair<qint64, QString> &b) {
                      return a.first < b.first;
                  });
        QVector<QPair<qint64, QString>> merged;
        for (const auto &b : found) {
            if (!merged.isEmpty() && b.first - merged.constLast().first < 18000)
                continue;
            merged << b;
        }
        const qint64 total = longCues.constLast().end;
        out << QStringLiteral("合并去重后 %1 个断点（全片 %2s）：\n")
                   .arg(merged.size()).arg(total / 1000);
        int firstHalf = 0, secondHalf = 0;
        for (const auto &b : merged) {
            out << QStringLiteral("  %1  %2\n")
                       .arg(hms(b.first), b.second);
            if (b.first < total / 2)
                ++firstHalf;
            else
                ++secondHalf;
        }
        out.flush();
        if (merged.isEmpty()) {
            note(QStringLiteral("[FAIL] 合并后一个断点都没有"));
            return 1;
        }
        // 覆盖性判据：断点不能全挤在前半段（只切开头就是这个症状）
        if (secondHalf == 0) {
            note(QStringLiteral("[FAIL] 断点全部落在前半段：多段覆盖有问题"));
            return 1;
        }
        note(QStringLiteral("前半段 %1 个 / 后半段 %2 个 → 覆盖全片")
                 .arg(firstHalf).arg(secondHalf));
        return 0;
    }
    if (mode == QStringLiteral("label")) {
        // 模拟本地段落检测的结果：取第 3/9/15/21 句作为断点位置，让 AI 起名
        QVector<int> indices{2, 8, 14, 20};
        QVector<qint64> positions;
        for (int i : indices)
            positions << cues.at(i).start;
        note(QStringLiteral("待命名断点数=%1").arg(positions.size()));
        out << apiBody(buildLabelPrompt(cues, indices));
        out.flush();
        return 0;
    }
    if (mode == QStringLiteral("parse")) {
        if (argc < 3) {
            note(QStringLiteral("用法: parse <resp.json> [find|label]"));
            return 2;
        }
        QFile f(QString::fromLocal8Bit(argv[2]));
        if (!f.open(QIODevice::ReadOnly)) {
            note(QStringLiteral("[FATAL] 打不开响应文件"));
            return 2;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        const QString content =
            doc.object().value(QStringLiteral("choices")).toArray().at(0).toObject()
                .value(QStringLiteral("message")).toObject().value(QStringLiteral("content"))
                .toString();
        if (content.isEmpty()) {
            note(QStringLiteral("[FAIL] 响应里没有 content（原始: %1）")
                     .arg(QString::fromUtf8(doc.toJson(QJsonDocument::Compact).left(300))));
            return 1;
        }
        const QHash<int, QString> rawMap = parseNumbered(content);
        // 经 App 真实的 cleanLabel 清洗后再看结果（模型爱输出「标签：xxx」前缀）
        QHash<int, QString> map;
        for (auto it = rawMap.constBegin(); it != rawMap.constEnd(); ++it)
            map.insert(it.key(), cleanLabel(it.value()));
        out << QStringLiteral("模型原始输出：\n") << content.trimmed()
            << QStringLiteral("\n\n清洗后得到 %1 条「序号. 标签」：\n").arg(map.size());
        QList<int> keys = map.keys();
        std::sort(keys.begin(), keys.end());
        int bad = 0;
        for (int k : keys) {
            const bool inRange = k >= 1 && k <= cues.size();
            if (!inRange)
                ++bad;
            out << QStringLiteral("  [%1] %2%3\n")
                       .arg(k)
                       .arg(map.value(k), inRange ? QString() : QStringLiteral("   <-- 行号越界"));
        }
        if (map.isEmpty()) {
            out << QStringLiteral("[FAIL] 一条都没解析出来\n");
            out.flush();
            return 1;
        }
        out << (bad == 0 ? QStringLiteral("\n==> 通过：全部行号落在字幕范围内\n")
                         : QStringLiteral("\n==> 注意：有 %1 条行号越界（App 会丢弃）\n").arg(bad));
        out.flush();
        return 0;
    }
    note(QStringLiteral("用法: clip_livecheck.exe find|label|parse"));
    return 2;
}
