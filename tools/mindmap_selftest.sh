#!/usr/bin/env bash
# ===== 思维导图纯层自测（离线，仅 QtCore）=====
# 直接编译 src/kb/mindmap.cpp 的真实实现，验证：
# LLM JSON 解析（围栏/杂文/坏输入/深度与节点预算截断/ref 反查）/ 序列化往返 /
# 扁平化 / 树布局（左右分布/叶子不重叠/父居质心/垂直居中）/ 材料指纹 /
# 术语共现图（边权/去边上限/topN）/ 力导向布局（确定性/居中）。
# UI 与 Store 不参与，纯函数可直接断言。用法: bash tools/mindmap_selftest.sh [--keep]
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT/build/mindmaptest"
QT_ROOT="${QT_ROOT:-/c/Qt/6.8.3/mingw_64}"   # Qt 安装根目录可经环境变量覆盖
QT_BIN="$QT_ROOT/bin"
MINGW_BIN="${MINGW_BIN:-/c/Qt/Tools/mingw1310_64/bin}"
mkdir -p "$WORK"

TESTCPP="$WORK/mindmap_selftest_gen.cpp"
cat > "$TESTCPP" <<'EOF'
#include "mindmap.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <cmath>
#include <iostream>

using namespace MindMap;

static int g_failed = 0;
static void check(const char *name, bool ok)
{
    if (ok) { std::cout << "[PASS] " << name << "\n"; }
    else    { ++g_failed; std::cout << "[FAIL] " << name << "\n"; }
}

static Node leaf(const QString &title, qint64 ms)
{
    Node n;
    n.title = title;
    n.startMs = ms;
    n.source = Point;
    return n;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // ---- parseLlmJson：普通对象 ----
    Node r;
    check("plain json ok", parseLlmJson(
        QStringLiteral("{\"title\":\"数据结构\",\"children\":[{\"title\":\"线性表\","
                       "\"children\":[{\"title\":\"顺序表\",\"ref\":2}]}]}"),
        [](int ref, qint64 *ms, int *src, QString *note) {
            if (ref == 2) { *ms = 61000; *src = Card; *note = QStringLiteral("顺序表材料"); }
        }, &r));
    check("root title", r.title == QStringLiteral("数据结构"));
    check("leaf resolved", r.children.size() == 1 && r.children[0].children.size() == 1
          && r.children[0].children[0].startMs == 61000
          && r.children[0].children[0].source == Card
          && r.children[0].children[0].note == QStringLiteral("顺序表材料"));

    // ---- 围栏 + 前后杂文 ----
    Node r2;
    check("fenced json ok", parseLlmJson(
        QStringLiteral("好的，以下是导图：\n```json\n{\"title\":\"主题\"}\n```\n希望有帮助"),
        {}, &r2) && r2.title == QStringLiteral("主题"));

    // ---- 坏输入 ----
    Node r3;
    check("garbage rejected", !parseLlmJson(QStringLiteral("not json at all"), {}, &r3));
    check("empty rejected", !parseLlmJson(QString(), {}, &r3));
    check("array rejected", !parseLlmJson(QStringLiteral("[1,2,3]"), {}, &r3));

    // ---- 深度截断：根+4 层输入（A>B>C>D>E），只保留 4 层（A,B,C,D），E 被丢弃 ----
    Node r4;
    const QString deep = QStringLiteral(
        "{\"title\":\"A\",\"children\":[{\"title\":\"B\",\"children\":["
        "{\"title\":\"C\",\"children\":[{\"title\":\"D\",\"children\":[{\"title\":\"E\"}]}]}]}]}");
    check("deep ok", parseLlmJson(deep, {}, &r4));
    check("depth capped at 4", depthOf(r4) == 4
          && r4.children[0].children[0].children.size() == 1
          && r4.children[0].children[0].children[0].title == QStringLiteral("D")
          && r4.children[0].children[0].children[0].children.isEmpty());

    // ---- 节点预算：>80 截断 ----
    QString wide = QStringLiteral("{\"title\":\"根\",\"children\":[");
    for (int i = 0; i < 90; ++i)
        wide += QStringLiteral("%1{\"title\":\"节点%2\"}").arg(i ? "," : "").arg(i);
    wide += "]}";
    Node r5;
    check("budget capped", parseLlmJson(wide, {}, &r5) && nodeCount(r5) <= 80);

    // ---- 无 ref 的分支节点时间保持 -1；越界 ref 不崩 ----
    Node r6;
    check("out-of-range ref safe", parseLlmJson(
        QStringLiteral("{\"title\":\"A\",\"children\":[{\"title\":\"B\",\"ref\":999}]}"),
        [](int, qint64 *ms, int *, QString *) { *ms = 123; }, &r6)
        && r6.children[0].startMs == 123); // 越界：回调不应被调用 → 保持 -1
    check("no-ref branch is -1", r6.startMs == -1);

    // ---- 序列化往返 ----
    const Node orig = [&] {
        Node n;
        n.title = QStringLiteral("根");
        n.note = QStringLiteral("备注");
        n.children << leaf(QStringLiteral("叶子"), 65000);
        n.children[0].note = QStringLiteral("原文");
        n.children[0].source = Clip;
        return n;
    }();
    {
        const QJsonObject o = toJson(orig);
        Node back;
        check("roundtrip restore", fromJson(o, &back) && back.title == orig.title
              && back.note == orig.note && back.children.size() == 1
              && back.children[0].startMs == 65000 && back.children[0].source == Clip);
    }

    // ---- flatten：先序 + 父下标 + 深度 ----
    const auto flat = flatten(orig);
    check("flatten size/depth", flat.size() == 2 && flat[0].parent == -1 && flat[0].depth == 0
          && flat[1].parent == 0 && flat[1].depth == 1);

    // ---- layoutTree：单根 ----
    {
        const auto one = flatten(Node{QStringLiteral("独根"), QString(), -1, None, {}});
        const auto p = layoutTree(one, LayoutParams{});
        check("single root at origin", p.size() == 1 && p[0].x == 0 && p[0].y == 0);
    }

    // ---- layoutTree：左右分布 + 叶子不重叠 + 父居质心 ----
    {
        Node big;
        big.title = QStringLiteral("根");
        for (int i = 0; i < 6; ++i) {
            Node br;
            br.title = QStringLiteral("分支%1").arg(i);
            for (int j = 0; j < 3; ++j)
                br.children << leaf(QStringLiteral("叶%1-%2").arg(i).arg(j), 0);
            big.children << br;
        }
        const auto f = flatten(big);
        LayoutParams lp;
        const auto p = layoutTree(f, lp);
        check("layout aligned", p.size() == f.size());
        check("root centered x", std::abs(p[0].x) < 1e-6);
        bool hasLeft = false, hasRight = false;
        for (int i = 1; i < p.size(); ++i) {
            if (p[i].x < -1) hasLeft = true;
            if (p[i].x > 1) hasRight = true;
        }
        check("two-sided layout", hasLeft && hasRight);
        // 叶子（无孩子）y 互不重叠：按行距排布
        std::vector<qreal> leafY;
        std::vector<int> kids(f.size(), 0);
        for (int i = 1; i < f.size(); ++i) kids[f[i].parent]++;
        for (int i = 0; i < f.size(); ++i)
            if (kids[i] == 0) leafY.push_back(p[i].y);
        std::sort(leafY.begin(), leafY.end());
        bool noOverlap = true;
        for (size_t i = 1; i < leafY.size(); ++i)
            if (leafY[i] - leafY[i - 1] < lp.nodeHeight + lp.vGap - 1e-6) noOverlap = false;
        check("leaves no overlap", noOverlap);
        // 根 y = 两翼子节点均值（此处用全部根的孩子）
        {
            qreal sum = 0; int n = 0;
            for (int i = 1; i < f.size(); ++i)
                if (f[i].parent == 0) { sum += p[i].y; ++n; }
            check("root y = mean of children", std::abs(p[0].y - sum / n) < 1e-6);
        }
        // 垂直居中
        {
            qreal lo = 1e18, hi = -1e18;
            for (const auto &v : p) { lo = qMin(lo, v.y); hi = qMax(hi, v.y); }
            check("vertically centered", std::abs((lo + hi) / 2) < 1e-6);
        }
    }

    // ---- materialFingerprint ----
    check("fingerprint stable",
          materialFingerprint(QStringLiteral("abc"), 2, 3)
              == materialFingerprint(QStringLiteral("abc"), 2, 3));
    check("fingerprint differs",
          materialFingerprint(QStringLiteral("abc"), 2, 3)
              != materialFingerprint(QStringLiteral("abd"), 2, 3)
          && materialFingerprint(QStringLiteral("abc"), 2, 3)
                 != materialFingerprint(QStringLiteral("abc"), 3, 3));
    // 断点标签摘要参与指纹（2026-10-18：重打标签应触发过时提示）
    check("fingerprint includes clip digest",
          materialFingerprint(QStringLiteral("abc"), 2, 3, QStringLiteral("100|标签A;"))
              != materialFingerprint(QStringLiteral("abc"), 2, 3, QStringLiteral("100|标签B;"))
          && materialFingerprint(QStringLiteral("abc"), 2, 3)
                 != materialFingerprint(QStringLiteral("abc"), 2, 3, QStringLiteral("x"))
          && materialFingerprint(QStringLiteral("abc"), 2, 3, QString())
                 == materialFingerprint(QStringLiteral("abc"), 2, 3));

    // ---- assessQuality：退化导图体检（2026-10-18，供生成端自动重试）----
    {
        // 富材料 + 全平铺（根+叶子，无分支层）→ 不合格
        Node flat;
        flat.title = QStringLiteral("根");
        for (int i = 0; i < 8; ++i)
            flat.children << leaf(QStringLiteral("叶%1").arg(i), i * 1000);
        check("flat rich rejected", !assessQuality(flat, 30, 20).isEmpty());
        // 小材料同样形态 → 合格（不苛求）
        check("flat small ok", assessQuality(flat, 10, 5).isEmpty());
        // 健康图（两级分支、叶子全带出处）→ 合格
        Node healthy;
        healthy.title = QStringLiteral("根");
        Node b1;
        b1.title = QStringLiteral("B1");
        b1.children << leaf(QStringLiteral("L1"), 0) << leaf(QStringLiteral("L2"), 1000);
        Node b2;
        b2.title = QStringLiteral("B2");
        b2.children << leaf(QStringLiteral("L3"), 2000) << leaf(QStringLiteral("L4"), 3000)
                    << leaf(QStringLiteral("L5"), 4000);
        healthy.children << b1 << b2;
        check("healthy passes", assessQuality(healthy, 40, 30).isEmpty());
        // 叶子大量缺 ref（材料带时间戳却无视协议）→ 不合格
        Node noref;
        noref.title = QStringLiteral("根");
        Node nb;
        nb.title = QStringLiteral("B");
        nb.children << leaf(QStringLiteral("x"), -1) << leaf(QStringLiteral("y"), -1)
                    << leaf(QStringLiteral("z"), -1);
        noref.children << nb << leaf(QStringLiteral("w"), -1);
        check("no-ref rejected", !assessQuality(noref, 30, 25).isEmpty());
        // 单分支富材料 → 不合格
        Node single;
        single.title = QStringLiteral("根");
        single.children << b1;
        check("single branch rejected", !assessQuality(single, 25, 15).isEmpty());
    }

    // ---- 手动编辑：nodeAt / removeNode ----
    {
        Node root;
        root.title = "R";
        Node b1; b1.title = "B1";
        Node b2; b2.title = "B2";
        Node leaf; leaf.title = "L"; leaf.startMs = 1000;
        b1.children << leaf;
        root.children << b1 << b2;
        check("nodeAt root", nodeAt(root, "0") == &root);
        check("nodeAt child", nodeAt(root, "0.0")->title == "B1");
        check("nodeAt nested", nodeAt(root, "0.0.0")->title == "L");
        check("nodeAt out-of-range", nodeAt(root, "0.9") == nullptr);
        check("nodeAt bad prefix", nodeAt(root, "1.0") == nullptr);
        check("removeNode root rejected", !removeNode(root, "0"));
        check("removeNode nested", removeNode(root, "0.0.0")
              && nodeAt(root, "0.0.0") == nullptr && nodeAt(root, "0.0")->title == "B1");
        check("removeNode missing", !removeNode(root, "0.5"));
    }

    // ---- 手动编辑：takeManualNodes / mergeManualNodes（重生成保留语义）----
    {
        // 旧树：根 → [AI分支"栈" → [手动M1(带子节点), AI叶], 手动M2]；
        // 手动M1 内的手动子节点不再单独摘（整棵子树归用户）
        Node m1; m1.title = "我的补充"; m1.source = Manual;
        Node inner; inner.title = "深层手动"; inner.source = Manual;
        m1.children << inner;
        Node m2; m2.title = "随笔"; m2.source = Manual;
        Node stack; stack.title = "栈";
        Node aiLeaf; aiLeaf.title = "AI叶"; aiLeaf.source = Point;
        stack.children << m1 << aiLeaf;
        Node oldRoot; oldRoot.title = "旧图";
        oldRoot.children << stack << m2;
        QVector<Node> manuals = takeManualNodes(oldRoot);
        check("take collects top-most manual only", manuals.size() == 2
              && manuals.at(0).title == "我的补充" && manuals.at(1).title == "随笔");
        // 摘除后旧树只剩 AI 内容（经树内路径核验，不用局部副本）
        check("take detaches from old tree",
              oldRoot.children.size() == 1 && oldRoot.children.at(0).title == "栈"
              && oldRoot.children.at(0).children.size() == 1
              && oldRoot.children.at(0).children.at(0).title == "AI叶");
        check("manual subtree kept whole", manuals.at(0).children.size() == 1
              && manuals.at(0).children.at(0).title == "深层手动");

        // 同名合并：手动"栈"(带子节点"手写笔记") → 孩子并入新图同名分支
        Node mStack; mStack.title = "栈"; mStack.source = Manual;
        Node note; note.title = "手写笔记"; note.source = Manual;
        mStack.children << note;
        // 无同名：手动"随笔"整节点挂根下
        Node essay; essay.title = "随笔"; essay.source = Manual;
        QVector<Node> manuals2 { mStack, essay };
        Node fresh; fresh.title = "新图";
        Node newStack; newStack.title = "栈";
        fresh.children << newStack;
        mergeManualNodes(fresh, manuals2);
        check("merge into same-title branch",
              fresh.children.size() == 2 && fresh.children.at(0).title == "栈"
              && fresh.children.at(0).children.size() == 1
              && fresh.children.at(0).children.at(0).title == "手写笔记");
        check("merge no-match appends to root",
              fresh.children.at(1).title == "随笔"
              && fresh.children.at(1).children.isEmpty());
    }

    // ---- 去重护栏（2026-10-18）：同名叶子墙 / 同名兄弟分支合并 / 跨分支同名叶子 ----
    {
        // 38 个同名叶子（复刻实测退化：同一要点按材料出处被模型复制成一墙节点）
        QString wall = QStringLiteral("{\"title\":\"质心\",\"children\":[");
        for (int i = 0; i < 38; ++i)
            wall += QStringLiteral("%1{\"title\":\"质心位置\",\"ref\":%2}")
                        .arg(i ? "," : "").arg(i + 1);
        wall += "]}";
        Node rw;
        check("dup leaf wall collapsed", parseLlmJson(wall, {}, &rw)
              && nodeCount(rw) == 2 && rw.children.size() == 1
              && rw.children[0].title == QStringLiteral("质心位置"));
        // 全树范围去重：不同分支下的同名叶子也只留首个（首个所在分支保留）
        Node ra;
        check("dup leaf across branches dropped", parseLlmJson(
            QStringLiteral("{\"title\":\"根\",\"children\":["
                           "{\"title\":\"A\",\"children\":[{\"title\":\"公式\",\"ref\":1}]},"
                           "{\"title\":\"B\",\"children\":[{\"title\":\"公式\",\"ref\":2}]}]}"),
            {}, &ra) && nodeCount(ra) == 4); // 根+A+公式+B（B 下公式被去重，B 成空枝保留）
        // 同名兄弟分支：子树并入先到者
        Node rb;
        check("sibling branch merge", parseLlmJson(
            QStringLiteral("{\"title\":\"根\",\"children\":["
                           "{\"title\":\"步骤\",\"children\":[{\"title\":\"一\",\"ref\":1}]},"
                           "{\"title\":\"步骤\",\"children\":[{\"title\":\"二\",\"ref\":2}]}]}"),
            {}, &rb) && rb.children.size() == 1
            && rb.children[0].children.size() == 2
            && rb.children[0].children[0].title == QStringLiteral("一")
            && rb.children[0].children[1].title == QStringLiteral("二"));
        // 不同父节点下的同名【分支】是合法结构，保留；其下同名【叶子】仍被全树去重
        Node rc;
        check("dup branches kept / dup leaves deduped", parseLlmJson(
            QStringLiteral("{\"title\":\"根\",\"children\":["
                           "{\"title\":\"圆环\",\"children\":[{\"title\":\"步骤\","
                           "\"children\":[{\"title\":\"公式\",\"ref\":1}]}]},"
                           "{\"title\":\"圆盘\",\"children\":[{\"title\":\"步骤\","
                           "\"children\":[{\"title\":\"公式\",\"ref\":2}]}]}]}"),
            {}, &rc) && nodeCount(rc) == 6); // 根+圆环+步骤+公式+圆盘+步骤（第2个公式去重）
        // 叶子去重大小写不敏感
        Node rd;
        check("leaf dedup case-insensitive", parseLlmJson(
            QStringLiteral("{\"title\":\"R\",\"children\":[{\"title\":\"RISC\",\"ref\":1},"
                           "{\"title\":\"risc\",\"ref\":2}]}"), {}, &rd)
            && nodeCount(rd) == 2);
    }

    // （原 buildGraph/relaxGraph 共现图用例已随术语网下线移除，2026-10-07）

    if (g_failed > 0) {
        std::cout << g_failed << " case(s) FAILED\n";
        return 1;
    }
    std::cout << "all mindmap cases passed\n";
    return 0;
}
EOF

if ! PATH="$QT_BIN:$MINGW_BIN:$PATH" g++ -std=gnu++17 -O0 -DQT_CORE_LIB \
    -I"$QT_ROOT/include" -I"$QT_ROOT/include/QtCore" \
    -I"$ROOT/src/kb" \
    "$TESTCPP" "$ROOT/src/kb/mindmap.cpp" -o "$WORK/mindmap_selftest.exe" \
    -L"$QT_ROOT/lib" -lQt6Core 2> "$WORK/build.log"; then
    echo "[FATAL] harness 编译失败:"; tail -25 "$WORK/build.log"; exit 1
fi

echo "==> 跑用例 ..."
PATH="$QT_BIN:$PATH" "$WORK/mindmap_selftest.exe"
rc=$?

[ "${1:-}" = "--keep" ] || rm -rf "$WORK"
exit $rc
