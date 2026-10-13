#!/usr/bin/env bash
# ===== 知识地图聚合层自测（离线，仅 QtCore）=====
# 直接编译 src/kb/knowledgemap.cpp 的真实实现，验证：
# 术语归一化分组（大小写/空白）/ 同源去重（path+时间+来源）/ 排序（视频数优先）/
# 空 term 丢弃 / 空输入。UI 与 Store 不参与，纯函数可直接断言。
# 用法: bash tools/knowledgemap_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/kbmaptest"
QT_ROOT="${QT_ROOT:-/c/Qt/6.8.3/mingw_64}"   # Qt 安装根目录可经环境变量覆盖
QT_BIN="$QT_ROOT/bin"
MINGW_BIN="${MINGW_BIN:-/c/Qt/Tools/mingw1310_64/bin}"
mkdir -p "$WORK"

TESTCPP="$WORK/knowledgemap_selftest_gen.cpp"
cat > "$TESTCPP" <<'EOF'
#include "knowledgemap.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <iostream>

using namespace KnowledgeMap;

static int g_failed = 0;
static void check(const char *name, bool ok)
{
    if (ok) { std::cout << "[PASS] " << name << "\n"; }
    else    { ++g_failed; std::cout << "[FAIL] " << name << "\n"; }
}

static Occurrence occ(const char *term, const char *path, qint64 ms, int source,
                      const char *snippet = "")
{
    Occurrence o;
    o.term = QString::fromUtf8(term);
    o.path = QString::fromUtf8(path);
    o.videoName = QFileInfo(o.path).fileName();
    o.startMs = ms;
    o.snippet = QString::fromUtf8(snippet);
    o.source = source;
    return o;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // ---- 空输入 ----
    check("empty input -> empty map", build({}).isEmpty());

    // ---- 归一化分组：大小写/连续空白视为同一术语，展示名保留首见原文 ----
    const auto m1 = build({
        occ("快速排序", "a.mp4", 1000, Point),
        occ("  快速排序  ", "b.mp4", 2000, Card),
        occ("Quick 排序", "c.mp4", 3000, Point), // 归一化后 "quick 排序" ≠ "快速排序"：单独一组
    });
    check("case/space merge: group count", m1.size() == 2);
    if (m1.size() == 2) {
        check("display keeps first spelling", m1[0].term == QStringLiteral("快速排序"));
        check("merged occurrences", m1[0].occurrences.size() == 2);
    }

    // ---- 同源去重：path+startMs+source 相同只留一条；不同来源同位置保留 ----
    const auto m2 = build({
        occ("二叉树", "a.mp4", 5000, Point, "s1"),
        occ("二叉树", "a.mp4", 5000, Point, "s1-dup"),
        occ("二叉树", "a.mp4", 5000, Card, "card-at-same-time"),
    });
    check("dedup same source", m2.size() == 1 && m2[0].occurrences.size() == 2);

    // ---- 排序：涉及视频数多的术语在前 ----
    const auto m3 = build({
        occ("术语A", "a.mp4", 1000, Point),
        occ("术语A", "a.mp4", 2000, Point),
        occ("术语A", "a.mp4", 3000, Point), // 1 视频 3 处
        occ("术语B", "a.mp4", 1000, Point),
        occ("术语B", "b.mp4", 2000, Point), // 2 视频 2 处
    });
    check("sort by video count desc", m3.size() == 2 && m3[0].term == QStringLiteral("术语B"));

    // ---- 组内排序：path 升序 → 时间升序 ----
    const auto m4 = build({
        occ("散列", "b.mp4", 8000, Point),
        occ("散列", "a.mp4", 9000, Point),
        occ("散列", "a.mp4", 1000, Point),
    });
    check("intra sort path+time",
          m4.size() == 1 && m4[0].occurrences.size() == 3
              && m4[0].occurrences[0].path == QStringLiteral("a.mp4")
              && m4[0].occurrences[0].startMs == 1000
              && m4[0].occurrences[1].startMs == 9000
              && m4[0].occurrences[2].path == QStringLiteral("b.mp4"));

    // ---- 空 term 丢弃 ----
    const auto m5 = build({
        occ("", "a.mp4", 1000, Point),
        occ("   ", "b.mp4", 2000, Point),
        occ("有效术语", "c.mp4", 3000, Point),
    });
    check("empty term dropped", m5.size() == 1 && m5[0].term == QStringLiteral("有效术语"));

    if (g_failed > 0) {
        std::cout << g_failed << " case(s) FAILED\n";
        return 1;
    }
    std::cout << "all knowledgemap cases passed\n";
    return 0;
}
EOF

if ! PATH="$QT_BIN:$MINGW_BIN:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I"$QT_ROOT/include" -I"$QT_ROOT/include/QtCore" \
    -I"$ROOT/src/kb" \
    "$TESTCPP" "$ROOT/src/kb/knowledgemap.cpp" -o "$WORK/knowledgemap_selftest.exe" \
    -L"$QT_ROOT/lib" -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$QT_BIN:$PATH" "$WORK/knowledgemap_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
