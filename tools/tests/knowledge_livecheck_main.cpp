// ===== 知识点抽取真实 API 往返校验 =====
// 两段式：body 模式用真实 buildPrompt 生成请求体（与 App 发出的完全一致）交给 curl；
// parse 模式把 API 原始响应喂给真实 parsePoints，验证 glm-4-flash-250414 是否按约定格式返回。
//   knowledge_livecheck.exe body            > request.json
//   knowledge_livecheck.exe parse resp.json
#include "knowledge_parsers_inline.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTextStream>
#include <cstdio>

using namespace Extracted;

namespace {

// 模拟一份真实的课堂总结（与 App 生成的 markdown 同构：带 [时:分:秒] 的要点行）
QString scenarioSummary()
{
    return QStringLiteral(
        "# 内容总结\n"
        "\n"
        "## 一句话概述\n"
        "[00:00:12] 本节课介绍了深度学习中多模态学习的基本概念与注意力机制。\n"
        "\n"
        "## 要点\n"
        "[00:01:05] 1) 多模态指同时处理文本、图像、语音等两种以上模态的数据\n"
        "[00:03:20] 2) 早期做法是分别提取各模态特征再拼接，称为早期融合\n"
        "[00:06:45] 3) 注意力机制让模型动态决定该关注输入的哪些部分\n"
        "[00:09:30] 4) Transformer 完全基于自注意力，不再使用循环结构\n"
        "[00:12:10] 5) 梯度消失是深层网络难以训练的主要原因\n"
        "\n"
        "## 总结建议\n"
        "[00:15:00] 建议重点复习注意力机制的计算过程\n");
}

QVector<QPair<qint64, QString>> scenarioClips()
{
    QVector<QPair<qint64, QString>> clips;
    clips << qMakePair<qint64, QString>(100000, QStringLiteral("第一题：多模态融合方式"));
    clips << qMakePair<qint64, QString>(400000, QStringLiteral("注意力机制推导"));
    return clips;
}

// 对应上述总结时间轴的字幕原文（仅用于验证出处片段能否反查到）
QVector<Subtitle::Cue> scenarioCues()
{
    QVector<Subtitle::Cue> cues;
    cues << Subtitle::Cue{65000, 69000, QStringLiteral("多模态就是同时用上文本图像语音这些不同的模态"), {}};
    cues << Subtitle::Cue{100000, 104000, QStringLiteral("先看第一题多模态的融合方式有哪几种"), {}};
    cues << Subtitle::Cue{200000, 204000, QStringLiteral("早期融合是把各个模态的特征拼在一起"), {}};
    cues << Subtitle::Cue{400000, 405000, QStringLiteral("下面推导注意力机制的计算过程"), {}};
    cues << Subtitle::Cue{565000, 569000, QStringLiteral("注意力机制的本质是加权求和"), {}};
    cues << Subtitle::Cue{900000, 904000, QStringLiteral("梯度消失会让浅层几乎收不到梯度"), {}};
    return cues;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const QString mode = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();

    const QVector<SourceLine> lines =
        buildSourceLines(scenarioSummary(), QVector<KnowledgeCard>(), scenarioClips());

    if (mode == QStringLiteral("body")) {
        // 与 App 完全相同的请求体（模型/温度/上限见 knowledgeextractor.cpp 的 ChatParams）
        QJsonObject body;
        body.insert(QStringLiteral("model"), QStringLiteral("glm-4-flash-250414"));
        body.insert(QStringLiteral("temperature"), 0.2);
        body.insert(QStringLiteral("max_tokens"), 4096);
        body.insert(QStringLiteral("stream"), false);
        body.insert(QStringLiteral("thinking"),
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("disabled")}});
        body.insert(QStringLiteral("messages"),
                    QJsonArray{QJsonObject{
                        {QStringLiteral("role"), QStringLiteral("user")},
                        {QStringLiteral("content"), buildPrompt(lines)}}});
        out << QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact));
        out.flush();
        return 0;
    }

    if (mode == QStringLiteral("parse")) {
        if (argc < 3) {
            std::printf("用法: knowledge_livecheck parse <api响应json>\n");
            return 2;
        }
        QFile f(QString::fromLocal8Bit(argv[2]));
        if (!f.open(QIODevice::ReadOnly)) {
            std::printf("打不开响应文件\n");
            return 2;
        }
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        const QString content = root.value(QStringLiteral("choices"))
                                    .toArray()
                                    .at(0)
                                    .toObject()
                                    .value(QStringLiteral("message"))
                                    .toObject()
                                    .value(QStringLiteral("content"))
                                    .toString();

        // 经 QTextStream 输出：printf+qPrintable 会转成本地 8 位编码，中文在管道里成乱码
        out << QStringLiteral("---- 模型原文 ----\n") << content.trimmed()
            << QStringLiteral("\n---- 解析结果 ----\n");
        const QVector<KnowledgePoint> pts =
            parsePoints(content, lines, scenarioCues(), QStringLiteral("/demo.mp4"));
        for (const KnowledgePoint &p : pts) {
            out << QStringLiteral("  %1  别名[%2]  出处 %3ms (%4)  片段: %5\n")
                       .arg(p.term, p.aliases.join(QLatin1Char('/')))
                       .arg(p.startMs)
                       .arg(p.source, p.snippet.left(36));
        }
        out << QStringLiteral("\n提取到 %1 个知识点（材料共 %2 行）\n")
                   .arg(pts.size())
                   .arg(lines.size());
        out.flush();
        return pts.isEmpty() ? 1 : 0;
    }

    std::printf("用法: knowledge_livecheck body | parse <响应json>\n");
    return 2;
}
