#!/usr/bin/env bash
# ===== 知识文档整合导出自测（离线）=====
# 从 src/kb/docexporter.cpp 抽取匿名命名空间的纯函数区（tsLabel/singleLine/大纲/
# 卡片渲染/术语索引），连同真实 mindmap.cpp/knowledgemap.cpp/cardstore.cpp 一起编译，
# 验证导出文档的 Markdown 组装规则。Store/DB 不参与（buildDocument 不在此测）。
# 注意：中文断言一律 QString::fromUtf8（QLatin1String 会按 Latin-1 解码成乱码，恒不相等）。
# 用法: bash tools/docexporter_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/doctest"
CLI_PATH="/c/Qt/6.8.3/mingw_64/bin"
MOC="$CLI_PATH/moc.exe"
mkdir -p "$WORK"

echo "==> moc 带 Q_OBJECT 的头（cardstore 依赖 historystore/logger）..."
for H in "$ROOT/src/app/logger.h" "$ROOT/src/app/historystore.h" "$ROOT/src/kb/cardstore.h"; do
    NAME="$(basename "$H" .h)"
    PATH="$CLI_PATH:$PATH" "$MOC" "$H" -o "$WORK/moc_$NAME.cpp" \
        -I"$ROOT/src/app" -I"$ROOT/src/kb" -I"$ROOT/src/subtitle" \
        || { echo "[FATAL] moc 失败: $H"; exit 1; }
done

echo "==> 生成自测源（抽取 docexporter.cpp 纯函数区）..."
TESTCPP="$WORK/docexporter_selftest_gen.cpp"
{
    cat <<'EOF'
#include "docassettypes.h"
#include "knowledgestore.h"
#include "mindmap.h"
#include "cardstore.h"

#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <iostream>

static int g_failed = 0;
static void check(const char *name, bool ok)
{
    if (ok) { std::cout << "[PASS] " << name << "\n"; }
    else    { ++g_failed; std::cout << "[FAIL] " << name << "\n"; }
}

// 中文断言辅助：源文件是 UTF-8，经 fromUtf8 才与 QStringLiteral 生成的 QString 等值
static QString u8(const char *s) { return QString::fromUtf8(s); }

// ==== 以下为 docexporter.cpp 匿名命名空间纯函数区的原样抽取 ====
EOF
    sed -n '/^namespace {$/,/^} \/\/ namespace$/p' "$ROOT/src/kb/docexporter.cpp"
    cat <<'EOF'
// ==== 抽取结束 ====

static MindMap::Node node(const QString &title, qint64 startMs = -1)
{
    MindMap::Node n;
    n.title = title;
    n.startMs = startMs;
    return n;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // ---- tsLabel：MM:SS / H:MM:SS（小时位不补零，与卡片列表/Obsidian 导出同口径）----
    check("ts 0 -> 00:00", tsLabel(0) == QLatin1String("00:00"));
    check("ts 65s -> 01:05", tsLabel(65000) == QLatin1String("01:05"));
    check("ts 3723s -> 1:02:03", tsLabel(3723000) == QLatin1String("1:02:03"));
    check("ts negative clamps", tsLabel(-5) == QLatin1String("00:00"));

    // ---- singleLine：换行折叠为空格并去首尾（\r\n 不产生双空格）----
    check("singleLine joins lines",
          singleLine(u8("快速排序\n详解\r\n第二行")) == u8("快速排序 详解 第二行"));
    check("singleLine trims", singleLine(u8("  标题 \n")) == u8("标题"));

    // ---- 导图大纲：层级缩进 + 叶子时间戳 ----
    MindMap::Node root = node(u8("数据结构"));
    MindMap::Node branch = node(u8("线性表"));
    branch.children << node(u8("数组"), 65000) << node(u8("链表"));
    root.children << branch;
    QStringList outline;
    appendOutlineLines(root, 0, &outline, QStringLiteral("a.mp4"));
    check("outline line count", outline.size() == 4);
    if (outline.size() == 4) {
        check("outline root no indent", outline.at(0) == u8("- 数据结构"));
        check("outline branch indent", outline.at(1) == u8("  - 线性表"));
        check("outline leaf with ts link", outline.at(2) == u8("    - 数组 [01:05](zhiying://open?video=a.mp4&t=65)"));
        check("outline leaf without ts", outline.at(3) == u8("    - 链表"));
    }

    // ---- 卡片渲染：标题单行化 / 类型名 / 关键词 / 正文 ----
    KnowledgeCard c;
    c.title = u8("快速排序\n详解");
    c.subType = QStringLiteral("keypoint");
    c.startMs = 65000;
    c.endMs = 125000;
    c.keywords << u8("分治") << u8(" 时间复杂度 ");
    c.summary = u8("核心思想：分治。\n[01:05] 处开始讲解。");
    const QString cardMd = cardToMarkdown(c, QStringLiteral("a.mp4"));
    check("card heading single-line", cardMd.contains(u8("### [01:05](zhiying://open?video=a.mp4&t=65) 快速排序 详解")));
    check("card type label", cardMd.contains(u8("- 类型：重点")));
    check("card interval", cardMd.contains(QLatin1String("01:05 ~ 02:05")));
    check("card keywords trimmed-joined", cardMd.contains(u8("- 关键词：分治、时间复杂度")));
    check("card body kept verbatim",
          cardMd.contains(u8("核心思想：分治。\n[01:05] 处开始讲解。")));
    // 详细讲解：非空时原文附加在摘要之后
    c.detail = u8("分治三步：分解、解决、合并。");
    check("card detail appended", cardToMarkdown(c, QStringLiteral("a.mp4")).contains(u8("分治三步：分解、解决、合并。")));
    // 无区间/无关键词时不输出空行字段
    KnowledgeCard c2;
    c2.title = u8("答疑示例");
    c2.type = KnowledgeCard::Qa;
    c2.startMs = 0;
    const QString card2Md = cardToMarkdown(c2, QStringLiteral("a.mp4"));
    check("qa card type label", card2Md.contains(u8("- 类型：答疑")));
    check("qa card no interval line", !card2Md.contains(u8("时间区间")));
    check("qa card no keyword line", !card2Md.contains(u8("关键词：")));
    check("card empty body omits blank", !card2Md.contains(QLatin1String("\n\n\n")));

    // ---- 知识点索引：术语加粗 + 别名 + 出处时间 + 片段（禁用 "[x](y)" 链接形态）----
    KnowledgePoint p1;
    p1.term = u8("多模态");
    p1.aliases << u8("多模态模型") << u8(" ");
    p1.startMs = 72000;
    p1.snippet = u8("视觉与语言联合建模");
    const QString pm = pointToMarkdown(p1, QStringLiteral("a.mp4"));
    check("point term bold", pm.contains(u8("**多模态**")));
    check("point aliases filtered+joined", pm.contains(u8("（多模态模型）")));
    check("point timestamp", pm.contains(QLatin1String("[01:12]")));
    check("point snippet", pm.contains(u8("：视觉与语言联合建模")));
    check("point no markdown-link shape", !pm.contains(QLatin1String("]（")));
    KnowledgePoint p2;
    p2.term = u8("零出处条目");
    check("point no-ts no-snippet minimal", pointToMarkdown(p2, QStringLiteral("a.mp4")) == u8("- **零出处条目**"));

    std::cout << (g_failed == 0 ? "ALL PASS" : "HAS FAILURES") << "\n";
    return g_failed == 0 ? 0 : 1;
}
EOF
} > "$TESTCPP"

echo "==> 编译 ..."
if ! PATH="$CLI_PATH:/c/Qt/Tools/mingw1310_64/bin:$PATH" g++ -std=gnu++17 -O0 \
    -I/c/Qt/6.8.3/mingw_64/include -I/c/Qt/6.8.3/mingw_64/include/QtCore \
    -I/c/Qt/6.8.3/mingw_64/include/QtGui -I/c/Qt/6.8.3/mingw_64/include/QtSql \
    -I"$ROOT/src/kb" -I"$ROOT/src/app" -I"$ROOT/src/subtitle" \
    "$TESTCPP" "$ROOT/src/kb/mindmap.cpp" \
    "$ROOT/src/kb/cardstore.cpp" \
    "$ROOT/src/app/historystore.cpp" "$ROOT/src/app/logger.cpp" \
    "$WORK/moc_cardstore.cpp" "$WORK/moc_historystore.cpp" "$WORK/moc_logger.cpp" \
    -o "$WORK/docexporter_selftest.exe" \
    -L/c/Qt/6.8.3/mingw_64/lib -lQt6Core -lQt6Gui -lQt6Sql 2> "$WORK/build.log"; then
    echo "[FATAL] 编译失败:"; tail -30 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$CLI_PATH:$PATH" "$WORK/docexporter_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
